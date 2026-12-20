import {
  acquireWakeLock,
  DEFAULT_JPEG_QUALITY,
  PLAYBACK_JPEG_FRAME_BUDGET_BYTES,
  encodeStillImage,
  transcodeWithCanvas,
} from "./canvas-transcoder.js";
// The device plays every video at this fixed rate (firmware config.h VIDEO_TARGET_FPS): encoding more frames only
// makes the file bigger and the video play in slow motion.
import { AVI_FPS } from "./avi-muxer.js";
import {
  MAX_DURATION_SECONDS,
  MAX_JPEG_FRAME_BYTES,
  QUANTIZER_LADDER,
  VIDEO_FILTER,
  formatBytes,
  safeBaseName,
  scanJpegFrames,
  sha256Fallback,
} from "./media.js";

const elements = {
  form: document.querySelector("#uploadForm"),
  videoInput: document.querySelector("#videoInput"),
  filenameInput: document.querySelector("#filenameInput"),
  nameField: document.querySelector("#nameField"),
  startButton: document.querySelector("#startButton"),
  dropZone: document.querySelector("#dropZone"),
  filePrompt: document.querySelector("#filePrompt"),
  fileMeta: document.querySelector("#fileMeta"),
  processPanel: document.querySelector("#processPanel"),
  phaseLabel: document.querySelector("#phaseLabel"),
  queueCounter: document.querySelector("#queueCounter"),
  percentLabel: document.querySelector("#percentLabel"),
  progressBar: document.querySelector("#progressBar"),
  meterFill: document.querySelector("#meterFill"),
  statusMessage: document.querySelector("#statusMessage"),
  quantizerValue: document.querySelector("#quantizerValue"),
  frameCountValue: document.querySelector("#frameCountValue"),
  outputSizeValue: document.querySelector("#outputSizeValue"),
  hashValue: document.querySelector("#hashValue"),
  refreshButton: document.querySelector("#refreshButton"),
  libraryState: document.querySelector("#libraryState"),
  videoList: document.querySelector("#videoList"),
  hostLabel: document.querySelector("#hostLabel"),
  mobileConnectionLabel: document.querySelector(".connection-mobile-label"),
  searchInput: document.querySelector("#searchInput"),
  filterAll: document.querySelector("#filterAll"),
  filterVideos: document.querySelector("#filterVideos"),
  filterPhotos: document.querySelector("#filterPhotos"),
  countAll: document.querySelector("#countAll"),
  countVideos: document.querySelector("#countVideos"),
  countPhotos: document.querySelector("#countPhotos"),
  bulkToolbar: document.querySelector("#bulkToolbar"),
  selectAllCheckbox: document.querySelector("#selectAllCheckbox"),
  selectedCount: document.querySelector("#selectedCount"),
  deleteBatchButton: document.querySelector("#deleteBatchButton"),
  storageBadge: document.querySelector("#storageBadge"),
  storageText: document.querySelector("#storageText"),
  storageMeterFill: document.querySelector("#storageMeterFill"),
  miniPlayer: document.querySelector("#miniPlayer"),
  miniPlayerStatus: document.querySelector("#miniPlayerStatus"),
  miniPlayerTitle: document.querySelector("#miniPlayerTitle"),
  miniPlayerIcon: document.querySelector("#miniPlayerIcon"),
  playerPrevBtn: document.querySelector("#playerPrevBtn"),
  playerPlayPauseBtn: document.querySelector("#playerPlayPauseBtn"),
  playerNextBtn: document.querySelector("#playerNextBtn"),
  playerStopBtn: document.querySelector("#playerStopBtn"),
  renameDialog: document.querySelector("#renameDialog"),
  renameForm: document.querySelector("#renameForm"),
  renameInput: document.querySelector("#renameInput"),
  renameFromLabel: document.querySelector("#renameFromLabel"),
  renameCancelBtn: document.querySelector("#renameCancelBtn"),
  seriesBar: document.querySelector("#seriesBar"),
  seriesPills: document.querySelector("#seriesPills"),
  seriesAllCount: document.querySelector("#seriesAllCount"),
  newSeriesBtn: document.querySelector("#newSeriesBtn"),
  playSelectedBtn: document.querySelector("#playSelectedBtn"),
  createSeriesFromSelectionBtn: document.querySelector("#createSeriesFromSelectionBtn"),
  seriesDialog: document.querySelector("#seriesDialog"),
  seriesForm: document.querySelector("#seriesForm"),
  seriesDialogTitle: document.querySelector("#seriesDialogTitle"),
  seriesNameInput: document.querySelector("#seriesNameInput"),
  seriesModalItems: document.querySelector("#seriesModalItems"),
  seriesModalItemCount: document.querySelector("#seriesModalItemCount"),
  seriesDeleteBtn: document.querySelector("#seriesDeleteBtn"),
  seriesCancelBtn: document.querySelector("#seriesCancelBtn"),
  seriesPickerSearch: document.querySelector("#seriesPickerSearch"),
  seriesPickerItems: document.querySelector("#seriesPickerItems"),
  seriesPickerAddAllBtn: document.querySelector("#seriesPickerAddAllBtn"),
  activeSeriesBanner: document.querySelector("#activeSeriesBanner"),
  activeSeriesTitle: document.querySelector("#activeSeriesTitle"),
  activeSeriesMeta: document.querySelector("#activeSeriesMeta"),
  playActiveSeriesBtn: document.querySelector("#playActiveSeriesBtn"),
  selectAllSeriesBtn: document.querySelector("#selectAllSeriesBtn"),
  editActiveSeriesBtn: document.querySelector("#editActiveSeriesBtn"),
  exitSeriesBtn: document.querySelector("#exitSeriesBtn"),
};

let busy = false;
let progressContext = null;
let activeTranscodeController = null;
let queuedFiles = [];
let catalogVideos = [];
let activeCategoryFilter = "all";
let activeSearchQuery = "";
let selectedFilenames = new Set();
let renamingOriginalFilename = null;
let isCurrentlyPlaying = false;
let currentPlayingFilename = null;
let activeSeriesId = "all";
let savedPlaylists = [];
let editingSeriesId = null;
let editingSeriesItems = [];

const MEDIA_UPLOAD_CHUNK_BYTES = 256 * 1024;
const MEDIA_CHUNK_MAX_ATTEMPTS = 5;
const MEDIA_CHUNK_RETRY_DELAYS_MS = [400, 900, 1800, 3500];
// fetch() cannot observe upload progress, so this is a whole-request deadline
// for one 256 KiB chunk (send + device SD write + reply). Keep it generous for
// slow-but-progressing links (120 s is ~2 KiB/s); the device itself aborts a
// chunk after 10 s without receiving any byte, and retries cover real stalls.
const BROWSER_UPLOAD_CHUNK_TIMEOUT_MS = 120000;
const UPLOAD_CONTROL_TIMEOUT_MS = 15000;
const ESTIMATED_JPEG_FRAME_BYTES = 128 * 1024;
const BROWSER_WORKING_MEMORY_BUDGET_BYTES = 512 * 1024 * 1024;
const MEMORY_WARNING_FRACTION = 0.75;
const TRANSCODE_IDLE_TIMEOUT_MS = 45000;
const PLAYBACK_WARNING_FRAME_FRACTION = 0.1;
const SD_BUSY_MESSAGE = "The SD card or playback engine is busy - please retry momentarily.";
const SD_BUSY_ERRORS = new Set([
  "SD card is busy",
  "SD lock timeout checking video directory",
  "SD lock timeout checking free space",
  "SD lock timeout creating partial video file",
  "SD lock timeout finalizing video file",
]);

const connectionHost = location.host || "framini.local";
if (elements.hostLabel) elements.hostLabel.textContent = connectionHost;
if (elements.mobileConnectionLabel) elements.mobileConnectionLabel.textContent = connectionHost;

function setProgress(phase, percent, message) {
  const bounded = Math.max(0, Math.min(100, Number.isFinite(percent) ? percent : 0));
  elements.processPanel.hidden = false;
  elements.phaseLabel.textContent = phase;
  elements.percentLabel.textContent = `${Math.round(bounded)}%`;
  elements.progressBar.setAttribute("aria-valuenow", String(Math.round(bounded)));
  elements.meterFill.style.width = `${bounded}%`;
  if (message) elements.statusMessage.textContent = message;
}

function setPanelState(state) {
  elements.processPanel.dataset.state = state;
}

function humanError(error) {
  const message = error instanceof Error && error.message
    ? error.message
    : String(error || "Unknown error");
  if (/already exists/i.test(message)) {
    return "A file with that filename already exists on this device. Please rename your file or choose a different target name.";
  }
  return SD_BUSY_ERRORS.has(message) ? SD_BUSY_MESSAGE : message;
}

function isImageFile(file) {
  if (!file) return false;
  return Boolean(file.type?.startsWith("image/"))
    || /\.(jpe?g|png|heic|heif|webp|avif|bmp|gif|tiff?)$/i.test(file.name);
}

function setSelectedFiles(filesList) {
  if (busy || elements.form.dataset.available !== "true") return;
  queuedFiles = Array.from(filesList || []);
  elements.form.dataset.hasSelection = String(queuedFiles.length > 0);
  if (!queuedFiles.length) {
    elements.filePrompt.textContent = "Choose videos or photos (multi-file supported)";
    elements.fileMeta.textContent = "Drag & drop files here · Batch queue will process sequentially";
    elements.startButton.disabled = true;
    return;
  }
  if (queuedFiles.length === 1) {
    const single = queuedFiles[0];
    elements.filePrompt.textContent = single.name;
    elements.fileMeta.textContent = `${formatBytes(single.size)} · ready for local processing`;
    elements.filenameInput.value = safeBaseName(single.name);
    elements.nameField.hidden = false;
    elements.startButton.querySelector("span:first-child").textContent = isImageFile(single)
      ? "Process & upload"
      : "Transcode & upload";
  } else {
    const totalBytes = queuedFiles.reduce((acc, f) => acc + f.size, 0);
    elements.filePrompt.textContent = `${queuedFiles.length} files selected for batch queue`;
    elements.fileMeta.textContent = `${formatBytes(totalBytes)} total · will process each file in sequence`;
    elements.nameField.hidden = true;
    elements.startButton.querySelector("span:first-child").textContent = `Process all ${queuedFiles.length} files`;
  }
  elements.startButton.disabled = false;
  setPanelState("");
}

elements.videoInput.addEventListener("change", () => setSelectedFiles(elements.videoInput.files));
for (const eventName of ["dragenter", "dragover"]) {
  elements.dropZone.addEventListener(eventName, (event) => {
    event.preventDefault();
    elements.dropZone.classList.add("is-dragging");
  });
}
for (const eventName of ["dragleave", "drop"]) {
  elements.dropZone.addEventListener(eventName, (event) => {
    event.preventDefault();
    elements.dropZone.classList.remove("is-dragging");
  });
}
elements.dropZone.addEventListener("drop", (event) => {
  const files = event.dataTransfer.files;
  if (files && files.length) setSelectedFiles(files);
});

async function browserDuration(file) {
  return new Promise((resolve) => {
    const video = document.createElement("video");
    const url = URL.createObjectURL(file);
    const finish = (value) => {
      clearTimeout(timer);
      video.removeAttribute("src");
      video.load();
      URL.revokeObjectURL(url);
      resolve(value);
    };
    const timer = setTimeout(() => finish(null), 15000);
    video.preload = "metadata";
    video.onloadedmetadata = () => {
      const value = video.duration;
      finish(Number.isFinite(value) && value > 0 ? value : null);
    };
    video.onerror = () => finish(null);
    video.src = url;
  });
}

function assertAllowedDuration(duration) {
  if (!Number.isFinite(duration) || duration <= 0) {
    throw new Error("Could not determine source video duration; the file may be corrupt or unsupported.");
  }
  if (duration > MAX_DURATION_SECONDS) {
    throw new Error(`Source is ${Math.ceil(duration / 60)} minutes long. The device limit is 20 minutes.`);
  }
}

function estimatedOutputBytes(duration, fps = AVI_FPS) {
  const frameCount = Math.ceil(duration * fps);
  return frameCount * (ESTIMATED_JPEG_FRAME_BYTES + 24) + 224;
}

function warnAboutBrowserMemory(duration, fps = AVI_FPS) {
  const estimatedBytes = estimatedOutputBytes(duration, fps);
  const estimatedPeakBytes = estimatedBytes * 2;
  if (estimatedPeakBytes > BROWSER_WORKING_MEMORY_BUDGET_BYTES) {
    const maxOutputBytes = BROWSER_WORKING_MEMORY_BUDGET_BYTES / 2;
    const maxFrames = Math.floor((maxOutputBytes - 224) / (ESTIMATED_JPEG_FRAME_BYTES + 24));
    const maxDuration = Math.max(1, Math.floor(maxFrames / fps));
    throw new Error(
      `This video is estimated to need about ${formatBytes(estimatedPeakBytes)} of browser memory while `
      + `building its ${formatBytes(estimatedBytes)} output. Trim it to roughly ${maxDuration} seconds or shorter.`
    );
  }
}

function formatEta(milliseconds) {
  if (!Number.isFinite(milliseconds)) return "estimating time remaining…";
  const seconds = Math.max(0, Math.ceil(milliseconds / 1000));
  if (seconds < 60) return `about ${seconds}s remaining`;
  return `about ${Math.ceil(seconds / 60)}m remaining`;
}

function playbackBudgetWarning(playbackBudget, frameCount) {
  if (!playbackBudget?.overBudgetFrames || !frameCount) return "";
  const overBudgetRatio = playbackBudget.overBudgetFrames / frameCount;
  if (overBudgetRatio < PLAYBACK_WARNING_FRAME_FRACTION) return "";
  return `Playback warning: ${playbackBudget.overBudgetFrames} of ${frameCount} frames exceeded the `
    + `${formatBytes(playbackBudget.targetBytes)} target.`;
}

async function nativeTranscodeAndValidate(file, signal, onMetadata, options = {}) {
  elements.quantizerValue.textContent = "native";
  setProgress("Extract", 0, "Using the browser's native decoder and JPEG encoder…");
  const result = await transcodeWithCanvas(file, {
    signal,
    quality: DEFAULT_JPEG_QUALITY,
    fitMode: options.fitMode || "cover",
    fps: options.fps || AVI_FPS,
    onMetadata,
    onProgress: ({
      framesDone,
      totalFrames,
      etaMs,
      quality,
      averageFrameBytes,
      totalFrameBytes,
      overBudgetFrames,
    }) => {
      elements.quantizerValue.textContent = `${Math.round(quality * 100)}% JPEG`;
      elements.frameCountValue.textContent = `${framesDone} / ${totalFrames}`;
      elements.outputSizeValue.textContent = `${formatBytes(averageFrameBytes)} avg · ${formatBytes(totalFrameBytes)}`;
      const percent = (framesDone / totalFrames) * 100;
      const budgetNote = overBudgetFrames
        ? ` · ${overBudgetFrames} frame(s) above ${formatBytes(PLAYBACK_JPEG_FRAME_BUDGET_BYTES)} target`
        : "";
      setProgress(
        "Extract",
        percent,
        `Extracting frame ${framesDone} of ${totalFrames} (${formatEta(etaMs)})${budgetNote}…`
      );
    },
  });

  setProgress("Validate", 100, "Scanning native output for JPEG frame boundaries…");
  const validation = scanJpegFrames(result.bytes);
  elements.frameCountValue.textContent = String(validation.frameCount);
  elements.outputSizeValue.textContent = `${formatBytes(validation.averageFrameSize)} avg · ${formatBytes(result.bytes.length)}`;

  if (!validation.frameCount || validation.hasUnterminatedFrame) {
    throw new Error("Native extraction produced invalid AVI or incomplete JPEG frames.");
  }
  if (validation.oversizedFrames) {
    throw new Error(
      `Native output had ${validation.oversizedFrames} frame(s) exceeding the ${MAX_JPEG_FRAME_BYTES / 1024} KiB firmware cap.`
    );
  }

  return {
    bytes: result.bytes,
    validation,
    mode: "native canvas",
    playbackWarning: playbackBudgetWarning(result.playbackBudget, validation.frameCount),
  };
}

function hex(bytes) {
  return [...new Uint8Array(bytes)].map((value) => value.toString(16).padStart(2, "0")).join("");
}

async function sha256(bytes) {
  if (globalThis.crypto?.subtle) {
    return hex(await crypto.subtle.digest("SHA-256", bytes));
  }
  await new Promise((resolve) => setTimeout(resolve, 0));
  return hex(sha256Fallback(bytes));
}

function wait(milliseconds) {
  return new Promise((resolve) => setTimeout(resolve, milliseconds));
}

async function postUploadJson(path, body, signal, maxAttempts = 4) {
  let lastError = null;
  for (let attempt = 0; attempt < maxAttempts; attempt += 1) {
    if (signal?.aborted) throw signal.reason || new DOMException("Aborted", "AbortError");
    const controller = new AbortController();
    const timeout = setTimeout(() => controller.abort(), UPLOAD_CONTROL_TIMEOUT_MS);
    const onAbort = () => controller.abort();
    signal?.addEventListener("abort", onAbort, { once: true });
    try {
      const response = await fetch(path, {
        method: "POST",
        headers: { "Content-Type": "application/json" },
        body: JSON.stringify(body),
        signal: controller.signal,
      });
      const data = await response.json().catch(() => ({}));
      if (response.ok) return data;
      const status = response.status;
      const error = new Error(data.error || data.message || `Request failed (HTTP ${status}).`);
      error.retryable = status >= 500 || status === 408 || status === 429;
      throw error;
    } catch (error) {
      lastError = error;
      if (signal?.aborted) throw signal.reason || error;
      const isNetworkOrTimeout = error?.name === "AbortError" || error instanceof TypeError;
      const retryable = error.retryable || isNetworkOrTimeout;
      if (!retryable || attempt + 1 >= maxAttempts) throw error;
      await wait(300 * (attempt + 1));
    } finally {
      clearTimeout(timeout);
      signal?.removeEventListener("abort", onAbort);
    }
  }
  throw lastError || new Error("Control request failed.");
}

async function uploadMedia(bytes, sha256Hex, filename, signal) {
  const startData = await postUploadJson("/api/videos/upload/start", {
    filename,
    size: bytes.length,
    sha256: sha256Hex,
    chunkSize: MEDIA_UPLOAD_CHUNK_BYTES,
  }, signal);
  const sessionId = startData.sessionId;
  if (!sessionId) throw new Error("Upload start response did not include a sessionId.");

  // Keep the phone's screen on for the whole upload: a locked screen suspends the tab and the upload stops.
  // The browser drops the lock whenever the page is hidden, so take it again when the page comes back.
  let wakeLock = await acquireWakeLock();
  const onVisible = async () => {
    if (document.visibilityState === "visible" && (!wakeLock || wakeLock.released)) wakeLock = await acquireWakeLock();
  };
  document.addEventListener("visibilitychange", onVisible);

  try {
    let offset = 0;
    while (offset < bytes.length) {
      if (signal?.aborted) throw signal.reason || new DOMException("Aborted", "AbortError");
      const chunkEnd = Math.min(offset + MEDIA_UPLOAD_CHUNK_BYTES, bytes.length);
      const chunk = bytes.subarray(offset, chunkEnd);
      let acceptedOffset = null;
      let lastError = null;

      for (let attempt = 0; attempt < MEDIA_CHUNK_MAX_ATTEMPTS; attempt += 1) {
        if (signal?.aborted) throw signal.reason || new DOMException("Aborted", "AbortError");
        const chunkStart = offset;
        const chunkController = new AbortController();
        const chunkTimeout = setTimeout(() => chunkController.abort(), BROWSER_UPLOAD_CHUNK_TIMEOUT_MS);
        const onAbort = () => chunkController.abort();
        signal?.addEventListener("abort", onAbort, { once: true });

        try {
          const response = await fetch("/api/videos/upload/chunk", {
            method: "POST",
            headers: {
              "Content-Type": "application/octet-stream",
              "X-Upload-Session": sessionId,
              "X-Upload-Offset": String(chunkStart),
            },
            body: chunk,
            signal: chunkController.signal,
          });
          const data = await response.json().catch(() => ({}));
          const status = response.status;
          const reportedOffset = Number(data.offset ?? data.nextOffset);
          if (response.ok && reportedOffset === chunkEnd) {
            acceptedOffset = chunkEnd;
            break;
          }
          if (status === 409 && reportedOffset === chunkEnd) {
            acceptedOffset = chunkEnd;
            break;
          }
          if (status === 409 && Number.isSafeInteger(reportedOffset) &&
              reportedOffset >= 0 && reportedOffset <= bytes.length &&
              reportedOffset !== chunkStart) {
            acceptedOffset = reportedOffset;
            break;
          }
          const error = new Error(data.error || data.message || `Upload failed (HTTP ${status}).`);
          error.retryable = status >= 500 || status === 408 || status === 429 ||
            (status === 409 && reportedOffset === chunkStart);
          throw error;
        } catch (error) {
          lastError = error;
          if (signal?.aborted) throw signal.reason || error;
          const isNetworkOrTimeout = error?.name === "AbortError" || error instanceof TypeError;
          const retryable = error.retryable || isNetworkOrTimeout;
          if (!retryable || attempt + 1 >= MEDIA_CHUNK_MAX_ATTEMPTS) throw error;
          const delayMs = MEDIA_CHUNK_RETRY_DELAYS_MS[Math.min(attempt, MEDIA_CHUNK_RETRY_DELAYS_MS.length - 1)];
          setProgress(
            "Retry",
            (chunkStart / bytes.length) * 100,
            `Chunk write interrupted; retrying in ${(delayMs / 1000).toFixed(1)}s…`
          );
          await wait(delayMs);
        } finally {
          clearTimeout(chunkTimeout);
          signal?.removeEventListener("abort", onAbort);
        }
      }
      if (acceptedOffset === null) throw lastError || new Error("Media chunk upload failed.");
      offset = acceptedOffset;
      setProgress("Upload", (offset / bytes.length) * 100, `${formatBytes(offset)} of ${formatBytes(bytes.length)} stored…`);
    }

    await postUploadJson("/api/videos/upload/finalize", { sessionId }, signal);
  } catch (error) {
    postUploadJson("/api/videos/upload/cancel", { sessionId }, null, 1).catch(() => {});
    throw error;
  } finally {
    document.removeEventListener("visibilitychange", onVisible);
    await wakeLock?.release().catch(() => {});
  }
}

// Process a single file from the queue
async function processSingleFile(file, index, totalCount, options, signal) {
  const isImage = isImageFile(file);
  const desiredBase = queuedFiles.length === 1 && elements.filenameInput.value
    ? safeBaseName(elements.filenameInput.value)
    : safeBaseName(file.name);

  if (totalCount > 1 && elements.queueCounter) {
    elements.queueCounter.hidden = false;
    elements.queueCounter.textContent = `Queue: ${index + 1} / ${totalCount}`;
  }

  if (isImage) {
    setProgress("Encode", 0, `[${index + 1}/${totalCount}] Encoding ${file.name}…`);
    const encoded = await encodeStillImage(file, {
      signal,
      fitMode: options.fitMode,
    });
    const { bytes, quality } = encoded;
    elements.quantizerValue.textContent = `${Math.round(quality * 100)}% JPEG`;
    elements.frameCountValue.textContent = "1";
    elements.outputSizeValue.textContent = formatBytes(bytes.length);

    setProgress("Hash", 100, "Computing SHA-256…");
    const digest = await sha256(bytes);
    elements.hashValue.textContent = digest;
    const filename = `${desiredBase}.jpg`;
    setProgress("Upload", 0, `Uploading ${filename} (${formatBytes(bytes.length)})…`);
    await uploadMedia(bytes, digest, filename, signal);
    return;
  }

  // Video processing
  setProgress("Inspect", 0, `[${index + 1}/${totalCount}] Probing ${file.name}…`);
  const duration = await browserDuration(file);
  if (duration !== null) {
    assertAllowedDuration(duration);
    warnAboutBrowserMemory(duration);
  }
  const transcode = await nativeTranscodeAndValidate(
    file,
    signal,
    ({ duration: nativeDuration }) => {
      assertAllowedDuration(nativeDuration);
      warnAboutBrowserMemory(nativeDuration);
    },
    options
  );

  const { bytes, validation, playbackWarning = "" } = transcode;
  if (validation.largestFrame > MAX_JPEG_FRAME_BYTES) {
    throw new Error("Source video too detailed for firmware buffers");
  }

  setProgress("Hash", 100, "Computing SHA-256 locally…");
  const digest = await sha256(bytes);
  elements.hashValue.textContent = digest;
  const filename = `${desiredBase}.avi`;
  setProgress(
    "Upload",
    0,
    `Sending ${filename} (${formatBytes(bytes.length)})…`
  );
  await uploadMedia(bytes, digest, filename, signal);
}

// Upload Form Handler
elements.form.addEventListener("submit", async (event) => {
  event.preventDefault();
  if (busy) {
    activeTranscodeController?.abort();
    setProgress("Cancel", 0, "Cancelling processing…");
    return;
  }
  if (!queuedFiles.length) return;
  if (elements.form.dataset.available !== "true") {
    setPanelState("error");
    setProgress("Unavailable", 0, "Uploads require a connected device with a mounted, writable SD card.");
    return;
  }

  const fitMode = document.querySelector('input[name="fitMode"]:checked')?.value || "cover";
  const options = { fitMode };

  busy = true;
  elements.form.dataset.processing = "true";
  document.dispatchEvent(new Event("framini:upload-state"));
  activeTranscodeController = new AbortController();
  elements.startButton.disabled = false;
  elements.startButton.querySelector("span:first-child").textContent = "Cancel batch";
  elements.startButton.querySelector("span:last-child").textContent = "×";
  setPanelState("");

  let completedCount = 0;
  try {
    for (let i = 0; i < queuedFiles.length; i++) {
      if (activeTranscodeController.signal.aborted) break;
      await processSingleFile(queuedFiles[i], i, queuedFiles.length, options, activeTranscodeController.signal);
      completedCount++;
    }
    if (activeTranscodeController?.signal?.aborted) {
      setProgress("Cancel", 0, `Batch cancelled after ${completedCount} of ${queuedFiles.length} file(s).`);
    } else {
      setPanelState("success");
      setProgress("Complete", 100, `Batch of ${queuedFiles.length} file(s) uploaded successfully!`);
      queuedFiles = [];
      elements.videoInput.value = "";
      elements.form.dataset.hasSelection = "false";
      elements.filePrompt.textContent = "Choose videos or photos (multi-file supported)";
      elements.fileMeta.textContent = "Drag & drop files here · Batch queue will process sequentially";
    }
    await loadVideos();
    await updateStorageInfo();
  } catch (error) {
    if (activeTranscodeController?.signal?.aborted) {
      setProgress("Cancel", 0, `Processing cancelled.`);
    } else {
      console.error(error);
      setPanelState("error");
      setProgress("Error", 0, humanError(error));
    }
  } finally {
    busy = false;
    elements.form.dataset.processing = "false";
    activeTranscodeController = null;
    if (elements.queueCounter) elements.queueCounter.hidden = true;
    elements.startButton.querySelector("span:first-child").textContent = "Transcode & upload";
    elements.startButton.querySelector("span:last-child").textContent = "→";
    elements.startButton.disabled = !queuedFiles.length;
    document.dispatchEvent(new Event("framini:upload-state"));
  }
});

// Storage query
async function updateStorageInfo() {
  try {
    const res = await fetch("/api/system/storage");
    if (!res.ok) return;
    const data = await res.json();
    if (!data.success) return;
    const totalGB = (data.totalBytes / (1024 ** 3)).toFixed(1);
    const usedMB = (data.usedBytes / (1024 ** 2)).toFixed(0);
    const usedPercent = data.totalBytes > 0 ? (data.usedBytes / data.totalBytes * 100).toFixed(0) : 0;
    if (elements.storageBadge && elements.storageText && elements.storageMeterFill) {
      elements.storageBadge.hidden = false;
      elements.storageText.textContent = `${usedMB} MB / ${totalGB} GB (${usedPercent}%)`;
      elements.storageMeterFill.style.width = `${Math.min(100, Math.max(2, usedPercent))}%`;
    }
  } catch {}
}

// Catalog & Library Management
async function loadPlaylists() {
  try {
    const res = await fetch("/api/playlists");
    if (!res.ok) return;
    const data = await res.json();
    activeSeriesId = data.activeId || "all";
    savedPlaylists = Array.isArray(data.playlists) ? data.playlists : [];
    renderSeriesPills();
  } catch (err) {
    console.error("Error loading playlists:", err);
  }
}

function renderSeriesPills() {
  if (!elements.seriesPills) return;
  if (elements.seriesAllCount) elements.seriesAllCount.textContent = `(${catalogVideos.length})`;

  elements.seriesPills.innerHTML = "";

  // All Media Pill
  const allBtn = document.createElement("button");
  allBtn.type = "button";
  allBtn.className = `series-pill ${activeSeriesId === "all" ? "is-active" : ""}`;
  allBtn.dataset.seriesId = "all";
  allBtn.innerHTML = `
    <span class="series-icon">📂</span>
    <span class="series-name">All Media</span>
    <span class="series-count">(${catalogVideos.length})</span>
  `;
  allBtn.addEventListener("click", () => activateSeries("all"));
  elements.seriesPills.appendChild(allBtn);

  // Custom Series Pills
  savedPlaylists.forEach(pl => {
    const btn = document.createElement("button");
    btn.type = "button";
    btn.className = `series-pill ${activeSeriesId === pl.id ? "is-active" : ""}`;
    btn.dataset.seriesId = pl.id;

    const icon = document.createElement("span");
    icon.className = "series-icon";
    icon.textContent = "🎨";

    const name = document.createElement("span");
    name.className = "series-name";
    name.textContent = pl.name || pl.id;

    const count = document.createElement("span");
    count.className = "series-count";
    count.textContent = `(${pl.count || pl.items?.length || 0})`;

    const playPillBtn = document.createElement("span");
    playPillBtn.className = "series-pill-play";
    playPillBtn.textContent = "▶";
    playPillBtn.title = `Play "${pl.name || pl.id}" now on ESP32`;
    playPillBtn.addEventListener("click", (e) => {
      e.stopPropagation();
      playSeriesDirectly(pl);
    });

    const editBtn = document.createElement("span");
    editBtn.className = "series-pill-edit";
    editBtn.textContent = "✎";
    editBtn.title = "Edit / Delete series";
    editBtn.addEventListener("click", (e) => {
      e.stopPropagation();
      openSeriesModal(pl);
    });

    btn.append(icon, name, count, playPillBtn, editBtn);
    btn.addEventListener("click", () => activateSeries(pl.id, true));
    elements.seriesPills.appendChild(btn);
  });

  renderActiveSeriesBanner();
}

function renderActiveSeriesBanner() {
  if (!elements.activeSeriesBanner) return;
  if (!activeSeriesId || activeSeriesId === "all" || activeSeriesId === "_quick") {
    elements.activeSeriesBanner.hidden = true;
    return;
  }
  const pl = savedPlaylists.find(p => p.id === activeSeriesId);
  if (!pl) {
    elements.activeSeriesBanner.hidden = true;
    return;
  }

  elements.activeSeriesBanner.hidden = false;
  if (elements.activeSeriesTitle) elements.activeSeriesTitle.textContent = pl.name || pl.id;
  if (elements.activeSeriesMeta) elements.activeSeriesMeta.textContent = `(${pl.count || pl.items?.length || 0} files)`;
}

async function playSeriesDirectly(pl) {
  if (!pl) return;
  try {
    await activateSeries(pl.id, false);
    const firstItem = pl.items && pl.items.length ? pl.items[0] : null;
    if (firstItem) {
      await playFileDirectly(firstItem);
    }
  } catch (err) {
    alert(`Could not play series: ${humanError(err)}`);
  }
}

async function activateSeries(seriesId, autoSelectFiles = false) {
  try {
    const res = await fetch("/api/playlists/activate", {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify({ id: seriesId }),
    });
    const data = await res.json().catch(() => ({}));
    if (res.ok && data.success) {
      activeSeriesId = seriesId;
      if (autoSelectFiles && seriesId !== "all") {
        const pl = savedPlaylists.find(p => p.id === seriesId);
        if (pl && Array.isArray(pl.items)) {
          selectedFilenames.clear();
          pl.items.forEach(item => {
            const clean = String(item).replace(/^\/videos\//i, "");
            selectedFilenames.add(clean);
          });
        }
      }
      renderSeriesPills();
      renderLibrary();
    }
  } catch (err) {
    console.error("Error activating series:", err);
  }
}

function openSeriesModal(series = null, prefillItems = []) {
  if (!elements.seriesDialog) return;
  editingSeriesId = series ? series.id : null;
  editingSeriesItems = series && Array.isArray(series.items)
    ? [...series.items]
    : (prefillItems.length ? [...prefillItems] : []);

  if (elements.seriesDialogTitle) {
    elements.seriesDialogTitle.textContent = series ? `Edit Series: ${series.name}` : "New Collage Series";
  }
  if (elements.seriesNameInput) {
    elements.seriesNameInput.value = series ? series.name : "";
  }
  if (elements.seriesPickerSearch) {
    elements.seriesPickerSearch.value = "";
  }
  if (elements.seriesDeleteBtn) {
    elements.seriesDeleteBtn.style.display = series ? "inline-flex" : "none";
  }
  renderSeriesModalItems();
  renderSeriesPickerItems();
  elements.seriesDialog.showModal();
}

function renderSeriesModalItems() {
  if (!elements.seriesModalItems) return;
  if (elements.seriesModalItemCount) {
    elements.seriesModalItemCount.textContent = String(editingSeriesItems.length);
  }
  if (editingSeriesItems.length === 0) {
    elements.seriesModalItems.innerHTML = `<li class="series-modal-item" style="color:var(--muted)">No files added yet. Use search below to add files.</li>`;
    return;
  }
  elements.seriesModalItems.innerHTML = "";
  editingSeriesItems.forEach((filename, idx) => {
    const li = document.createElement("li");
    li.className = "series-modal-item";

    const nameSpan = document.createElement("span");
    nameSpan.textContent = filename;

    const removeBtn = document.createElement("button");
    removeBtn.type = "button";
    removeBtn.className = "series-modal-item-remove";
    removeBtn.textContent = "✕";
    removeBtn.title = "Remove from series";
    removeBtn.addEventListener("click", () => {
      editingSeriesItems.splice(idx, 1);
      renderSeriesModalItems();
      renderSeriesPickerItems();
    });

    li.append(nameSpan, removeBtn);
    elements.seriesModalItems.appendChild(li);
  });
}

function renderSeriesPickerItems() {
  if (!elements.seriesPickerItems) return;
  const q = String(elements.seriesPickerSearch?.value || "").toLowerCase().trim();
  const filtered = catalogVideos.filter(item => {
    const name = String(item.filename || "").toLowerCase();
    return !q || name.includes(q);
  });

  if (filtered.length === 0) {
    elements.seriesPickerItems.innerHTML = `<li class="series-picker-item" style="color:var(--muted)">No matching files in library.</li>`;
    return;
  }

  elements.seriesPickerItems.innerHTML = "";
  const seriesSet = new Set(editingSeriesItems.map(s => String(s).toLowerCase()));

  filtered.forEach(video => {
    const filename = String(video.filename || "");
    const inSeries = seriesSet.has(filename.toLowerCase()) || seriesSet.has(filename.replace(/^\/videos\//i, "").toLowerCase());

    const li = document.createElement("li");
    li.className = "series-picker-item";

    const nameSpan = document.createElement("span");
    nameSpan.className = "series-picker-item-name";
    nameSpan.textContent = filename;
    nameSpan.title = filename;

    if (inSeries) {
      const addedTag = document.createElement("span");
      addedTag.className = "series-picker-item-added";
      addedTag.textContent = "✓ In series";
      li.append(nameSpan, addedTag);
    } else {
      const addBtn = document.createElement("button");
      addBtn.type = "button";
      addBtn.className = "series-picker-item-add";
      addBtn.textContent = "+ Add";
      addBtn.addEventListener("click", () => {
        editingSeriesItems.push(filename);
        renderSeriesModalItems();
        renderSeriesPickerItems();
      });
      li.append(nameSpan, addBtn);
    }

    elements.seriesPickerItems.appendChild(li);
  });
}

async function loadVideos() {
  elements.refreshButton.disabled = true;
  elements.libraryState.hidden = false;
  elements.libraryState.textContent = "Reading device catalog…";
  try {
    const response = await fetch("/api/videos", { cache: "no-store" });
    const data = await response.json().catch(() => ({}));
    if (!response.ok) throw new Error(data.error || data.message || `HTTP ${response.status}`);
    catalogVideos = Array.isArray(data) ? data : (data.videos || []);
    await loadPlaylists();
    renderLibrary();
    await updateStorageInfo();
  } catch (error) {
    console.error(error);
    catalogVideos = [];
    renderLibrary();
    elements.libraryState.textContent = `Could not read device catalog: ${humanError(error)}`;
  } finally {
    elements.refreshButton.disabled = false;
  }
}

function getFilteredVideos() {
  let list = catalogVideos;
  if (activeSeriesId && activeSeriesId !== "all" && activeSeriesId !== "_quick") {
    const pl = savedPlaylists.find(p => p.id === activeSeriesId);
    if (pl && Array.isArray(pl.items)) {
      const allowed = new Set(pl.items.map(s => s.toLowerCase()));
      list = catalogVideos.filter(item => {
        const name = String(item.filename || "").toLowerCase();
        return allowed.has(name) || allowed.has(name.replace(/^\/videos\//i, ""));
      });
    }
  }
  return list.filter(item => {
    const name = String(item.filename || "").toLowerCase();
    const matchesSearch = !activeSearchQuery || name.includes(activeSearchQuery.toLowerCase());
    if (!matchesSearch) return false;
    if (activeCategoryFilter === "videos") return /\.avi$/i.test(name);
    if (activeCategoryFilter === "photos") return /\.(jpe?g|png)$/i.test(name);
    return true;
  });
}

function renderLibrary() {
  const totalCount = catalogVideos.length;
  const videoCount = catalogVideos.filter(v => /\.avi$/i.test(v.filename)).length;
  const photoCount = catalogVideos.filter(v => /\.(jpe?g|png)$/i.test(v.filename)).length;

  if (elements.countAll) elements.countAll.textContent = String(totalCount);
  if (elements.countVideos) elements.countVideos.textContent = String(videoCount);
  if (elements.countPhotos) elements.countPhotos.textContent = String(photoCount);

  const filtered = getFilteredVideos();

  elements.videoList.replaceChildren(...filtered.map((video, index) => createVideoRow(video, index)));
  elements.libraryState.textContent = filtered.length
    ? `${filtered.length} media item${filtered.length === 1 ? "" : "s"} found.`
    : (totalCount === 0 ? "No media on this device yet." : "No items match your filter.");

  updateBulkToolbar();
}

function createVideoRow(video, index) {
  const filename = String(video.filename ?? "Unnamed");
  const isJpg = /\.(jpe?g|png)$/i.test(filename);
  const row = document.createElement("li");
  row.className = "video-row";
  if (isCurrentlyPlaying && currentPlayingFilename === filename) {
    row.classList.add("is-active-playing");
  }

  const checkbox = document.createElement("input");
  checkbox.type = "checkbox";
  checkbox.className = "video-checkbox";
  checkbox.checked = selectedFilenames.has(filename);
  checkbox.addEventListener("change", () => {
    if (checkbox.checked) selectedFilenames.add(filename);
    else selectedFilenames.delete(filename);
    updateBulkToolbar();
  });

  const glyph = document.createElement("span");
  glyph.className = "video-glyph";
  glyph.textContent = isJpg ? "🖼️" : "🎬";

  const infoBlock = document.createElement("div");
  infoBlock.className = "video-info-block";

  const titleRow = document.createElement("div");
  titleRow.className = "video-title-row";
  const nameSpan = document.createElement("span");
  nameSpan.className = "video-name";
  nameSpan.textContent = filename;

  const renameBtn = document.createElement("button");
  renameBtn.type = "button";
  renameBtn.className = "rename-btn";
  renameBtn.textContent = "Rename";
  renameBtn.addEventListener("click", () => openRenameModal(filename));

  titleRow.append(nameSpan, renameBtn);

  const metaTag = document.createElement("span");
  metaTag.className = "video-meta-tag";
  metaTag.textContent = `${formatBytes(Number(video.size))} · ${isJpg ? "Photo" : "MJPEG AVI"}`;

  infoBlock.append(titleRow, metaTag);

  const actions = document.createElement("div");
  actions.className = "video-row-actions";

  const playBtn = document.createElement("button");
  playBtn.type = "button";
  playBtn.className = "play-btn";
  playBtn.innerHTML = `<span>▶</span> Play`;
  playBtn.title = "Play directly on ESP32 display";
  playBtn.addEventListener("click", () => playFileDirectly(filename));

  const deleteBtn = document.createElement("button");
  deleteBtn.type = "button";
  deleteBtn.className = "delete-button";
  deleteBtn.textContent = "Delete";
  deleteBtn.addEventListener("click", () => deleteVideo(filename, deleteBtn));

  actions.append(playBtn, deleteBtn);
  row.append(checkbox, glyph, infoBlock, actions);
  return row;
}

function updateBulkToolbar() {
  const filtered = getFilteredVideos();
  const count = selectedFilenames.size;
  if (elements.bulkToolbar) {
    elements.bulkToolbar.hidden = (catalogVideos.length === 0);
    if (elements.selectedCount) elements.selectedCount.textContent = String(count);
    if (elements.deleteBatchButton) elements.deleteBatchButton.disabled = (count === 0);
    if (elements.playSelectedBtn) elements.playSelectedBtn.disabled = (count === 0);
    if (elements.createSeriesFromSelectionBtn) elements.createSeriesFromSelectionBtn.disabled = (count === 0);
    if (elements.selectAllCheckbox) {
      const allFilteredSelected = filtered.length > 0 && filtered.every(v => selectedFilenames.has(String(v.filename)));
      elements.selectAllCheckbox.checked = allFilteredSelected;
      elements.selectAllCheckbox.indeterminate = !allFilteredSelected && filtered.some(v => selectedFilenames.has(String(v.filename)));
    }
  }
}

// Bulk Selection Actions
if (elements.selectAllCheckbox) {
  elements.selectAllCheckbox.addEventListener("change", () => {
    const filtered = getFilteredVideos();
    if (elements.selectAllCheckbox.checked) {
      filtered.forEach(v => selectedFilenames.add(String(v.filename)));
    } else {
      filtered.forEach(v => selectedFilenames.delete(String(v.filename)));
    }
    renderLibrary();
  });
}

if (elements.playSelectedBtn) {
  elements.playSelectedBtn.addEventListener("click", async () => {
    const items = Array.from(selectedFilenames);
    if (!items.length) return;
    elements.playSelectedBtn.disabled = true;
    try {
      const res = await fetch("/api/playlists/play-selected", {
        method: "POST",
        headers: { "Content-Type": "application/json" },
        body: JSON.stringify({ items }),
      });
      const data = await res.json().catch(() => ({}));
      if (!res.ok || !data.success) throw new Error(data.error || `HTTP ${res.status}`);
      activeSeriesId = "_quick";
      await loadPlaylists();
      renderLibrary();
    } catch (err) {
      alert(`Could not play selected: ${humanError(err)}`);
    } finally {
      elements.playSelectedBtn.disabled = false;
    }
  });
}

if (elements.createSeriesFromSelectionBtn) {
  elements.createSeriesFromSelectionBtn.addEventListener("click", () => {
    const items = Array.from(selectedFilenames);
    if (!items.length) return;
    openSeriesModal(null, items);
  });
}

if (elements.newSeriesBtn) {
  elements.newSeriesBtn.addEventListener("click", () => {
    openSeriesModal(null, []);
  });
}

if (elements.playActiveSeriesBtn) {
  elements.playActiveSeriesBtn.addEventListener("click", () => {
    const pl = savedPlaylists.find(p => p.id === activeSeriesId);
    if (pl) playSeriesDirectly(pl);
  });
}

if (elements.selectAllSeriesBtn) {
  elements.selectAllSeriesBtn.addEventListener("click", () => {
    const filtered = getFilteredVideos();
    filtered.forEach(v => selectedFilenames.add(String(v.filename)));
    renderLibrary();
  });
}

if (elements.editActiveSeriesBtn) {
  elements.editActiveSeriesBtn.addEventListener("click", () => {
    const pl = savedPlaylists.find(p => p.id === activeSeriesId);
    if (pl) openSeriesModal(pl);
  });
}

if (elements.exitSeriesBtn) {
  elements.exitSeriesBtn.addEventListener("click", () => {
    activateSeries("all");
  });
}

if (elements.seriesCancelBtn && elements.seriesDialog) {
  elements.seriesCancelBtn.addEventListener("click", () => {
    elements.seriesDialog.close();
  });
}

if (elements.seriesPickerSearch) {
  elements.seriesPickerSearch.addEventListener("input", () => {
    renderSeriesPickerItems();
  });
}

if (elements.seriesPickerAddAllBtn) {
  elements.seriesPickerAddAllBtn.addEventListener("click", () => {
    const q = String(elements.seriesPickerSearch?.value || "").toLowerCase().trim();
    const filtered = catalogVideos.filter(item => {
      const name = String(item.filename || "").toLowerCase();
      return !q || name.includes(q);
    });
    const seriesSet = new Set(editingSeriesItems.map(s => String(s).toLowerCase()));
    filtered.forEach(video => {
      const filename = String(video.filename || "");
      const clean = filename.replace(/^\/videos\//i, "");
      if (!seriesSet.has(filename.toLowerCase()) && !seriesSet.has(clean.toLowerCase())) {
        editingSeriesItems.push(filename);
        seriesSet.add(filename.toLowerCase());
      }
    });
    renderSeriesModalItems();
    renderSeriesPickerItems();
  });
}

if (elements.seriesDeleteBtn) {
  elements.seriesDeleteBtn.addEventListener("click", async () => {
    if (!editingSeriesId || !confirm("Delete this series from the device?")) return;
    elements.seriesDeleteBtn.disabled = true;
    try {
      const res = await fetch("/api/playlists/delete", {
        method: "POST",
        headers: { "Content-Type": "application/json" },
        body: JSON.stringify({ id: editingSeriesId }),
      });
      if (elements.seriesDialog) elements.seriesDialog.close();
      await loadPlaylists();
      renderLibrary();
    } catch (err) {
      alert(`Could not delete series: ${humanError(err)}`);
    } finally {
      elements.seriesDeleteBtn.disabled = false;
    }
  });
}

if (elements.seriesForm) {
  elements.seriesForm.addEventListener("submit", async (e) => {
    e.preventDefault();
    const name = elements.seriesNameInput?.value.trim();
    if (!name) return;
    const id = editingSeriesId || name.toLowerCase().replace(/[^a-z0-9_-]/g, "_").slice(0, 32) || `series_${Date.now()}`;
    const items = editingSeriesItems;
    if (!items.length) {
      alert("Please include at least one media file in the series.");
      return;
    }
    const saveBtn = elements.seriesForm.querySelector("#seriesSaveBtn");
    if (saveBtn) saveBtn.disabled = true;
    try {
      const res = await fetch("/api/playlists/save", {
        method: "POST",
        headers: { "Content-Type": "application/json" },
        body: JSON.stringify({ id, name, items }),
      });
      const data = await res.json().catch(() => ({}));
      if (!res.ok || !data.success) throw new Error(data.error || `HTTP ${res.status}`);
      if (elements.seriesDialog) elements.seriesDialog.close();
      await loadPlaylists();
      renderLibrary();
    } catch (err) {
      alert(`Could not save series: ${humanError(err)}`);
    } finally {
      if (saveBtn) saveBtn.disabled = false;
    }
  });
}

if (elements.deleteBatchButton) {
  elements.deleteBatchButton.addEventListener("click", async () => {
    const filenames = Array.from(selectedFilenames);
    if (!filenames.length || !confirm(`Delete ${filenames.length} selected files from this device?`)) return;
    elements.deleteBatchButton.disabled = true;
    try {
      const res = await fetch("/api/videos/delete-batch", {
        method: "POST",
        headers: { "Content-Type": "application/json" },
        body: JSON.stringify({ filenames }),
      });
      const data = await res.json().catch(() => ({}));
      if (!res.ok) throw new Error(data.error || data.message || `HTTP ${res.status}`);
      selectedFilenames.clear();
      await loadVideos();
    } catch (err) {
      alert(`Batch delete error: ${humanError(err)}`);
    } finally {
      elements.deleteBatchButton.disabled = false;
    }
  });
}

// Search & Filter Listeners
if (elements.searchInput) {
  elements.searchInput.addEventListener("input", (e) => {
    activeSearchQuery = e.target.value.trim();
    renderLibrary();
  });
}

[elements.filterAll, elements.filterVideos, elements.filterPhotos].forEach(btn => {
  if (!btn) return;
  btn.addEventListener("click", () => {
    [elements.filterAll, elements.filterVideos, elements.filterPhotos].forEach(b => b?.classList.remove("active"));
    btn.classList.add("active");
    activeCategoryFilter = btn.dataset.filter || "all";
    renderLibrary();
  });
});

// Single Delete
async function deleteVideo(filename, button) {
  if (!filename || !confirm(`Delete ${filename} from this device?`)) return;
  button.disabled = true;
  try {
    const response = await fetch("/api/videos/delete", {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify({ filename }),
    });
    const data = await response.json().catch(() => ({}));
    if (!response.ok) throw new Error(data.error || data.message || `HTTP ${response.status}`);
    selectedFilenames.delete(filename);
    await loadVideos();
  } catch (error) {
    console.error(error);
    alert(`Delete failed: ${humanError(error)}`);
    button.disabled = false;
  }
}

// Direct Play Trigger
async function playFileDirectly(filename) {
  try {
    const res = await fetch("/api/playback/play", {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify({ filename }),
    });
    if (!res.ok) {
      const data = await res.json().catch(() => ({}));
      throw new Error(data.error || data.message || `HTTP ${res.status}`);
    }
    currentPlayingFilename = filename;
    isCurrentlyPlaying = true;
    renderLibrary();
    updateMiniPlayer(true, filename, 0, 0);
  } catch (err) {
    alert(`Play failed: ${humanError(err)}`);
  }
}

// Rename Dialog
function openRenameModal(filename) {
  renamingOriginalFilename = filename;
  const extMatch = filename.match(/(\.[^.]+)$/);
  const base = extMatch ? filename.slice(0, -extMatch[1].length) : filename;
  if (elements.renameFromLabel) elements.renameFromLabel.textContent = `Rename ${filename}:`;
  if (elements.renameInput) elements.renameInput.value = base;
  if (elements.renameDialog) elements.renameDialog.showModal();
}

if (elements.renameCancelBtn) {
  elements.renameCancelBtn.addEventListener("click", () => elements.renameDialog.close());
}

if (elements.renameForm) {
  elements.renameForm.addEventListener("submit", async (e) => {
    e.preventDefault();
    const newBase = safeBaseName(elements.renameInput.value);
    if (!newBase || !renamingOriginalFilename) return;
    const extMatch = renamingOriginalFilename.match(/(\.[^.]+)$/);
    const newFilename = `${newBase}${extMatch ? extMatch[1] : ""}`;
    elements.renameDialog.close();

    try {
      const res = await fetch("/api/videos/rename", {
        method: "POST",
        headers: { "Content-Type": "application/json" },
        body: JSON.stringify({ from: renamingOriginalFilename, to: newFilename }),
      });
      const data = await res.json().catch(() => ({}));
      if (!res.ok) throw new Error(data.error || data.message || `HTTP ${res.status}`);
      if (selectedFilenames.has(renamingOriginalFilename)) {
        selectedFilenames.delete(renamingOriginalFilename);
        selectedFilenames.add(newFilename);
      }
      await loadVideos();
    } catch (err) {
      alert(`Rename error: ${humanError(err)}`);
    }
  });
}

// Mini-Player Remote Controls
async function sendPlaybackControl(action) {
  try {
    await fetch("/api/playback/control", {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify({ action }),
    });
  } catch {}
}

if (elements.playerPrevBtn) elements.playerPrevBtn.addEventListener("click", () => sendPlaybackControl("prev"));
if (elements.playerStopBtn) elements.playerStopBtn.addEventListener("click", () => sendPlaybackControl("stop"));
if (elements.playerNextBtn) elements.playerNextBtn.addEventListener("click", () => sendPlaybackControl("next"));

function updateMiniPlayer(playing, filename, position, total) {
  isCurrentlyPlaying = playing;
  currentPlayingFilename = filename;
  if (elements.miniPlayerStatus) {
    elements.miniPlayerStatus.textContent = playing ? "NOW PLAYING" : "IDLE";
  }
  if (elements.miniPlayerTitle) {
    elements.miniPlayerTitle.textContent = filename ? `${filename} (${position}/${total})` : "No media playing";
  }
  if (elements.miniPlayerIcon) {
    elements.miniPlayerIcon.textContent = /\.(jpe?g|png)$/i.test(filename) ? "🖼️" : "🎬";
  }
}

// Playback Status Poller
async function pollPlaybackStatus() {
  try {
    const res = await fetch("/api/playback/status");
    if (res.ok) {
      const data = await res.json();
      if (data.success) {
        updateMiniPlayer(data.playing, data.filename, data.position, data.total);
      }
    }
  } catch {}
}

setInterval(pollPlaybackStatus, 2000);
pollPlaybackStatus();

elements.refreshButton.addEventListener("click", loadVideos);
loadVideos();
