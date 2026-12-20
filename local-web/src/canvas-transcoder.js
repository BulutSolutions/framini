import { muxMjpegAvi, AVI_FPS, AVI_HEIGHT, AVI_WIDTH } from "./avi-muxer.js";
import { MAX_JPEG_FRAME_BYTES } from "./media.js";

const METADATA_TIMEOUT_MS = 15_000;
const SEEK_TIMEOUT_MS = 10_000;
const SETTLE_DELAYS_MS = [50, 100, 200];
// The old 14 KiB budget was based on SD write throughput (~150 KiB/s during
// uploads), but playback reads from the card and SD reads are much faster. A
// 22.6 KiB/frame video (4.6 MB total, ~180 KiB/s) plays smoothly, while a
// 68 KiB/frame video (13.8 MB, ~544 KiB/s) is unplayable. At 8 fps, 32 KiB/frame
// is ~256 KiB/s, comfortably between those proven-good and proven-bad points.
export const PLAYBACK_JPEG_FRAME_BUDGET_BYTES = 32 * 1024;
// The backoff loop only steps down, so starting at 60% lets simple frames use
// the larger budget at higher quality instead of needlessly capping them at 50%.
export const DEFAULT_JPEG_QUALITY = 0.60;
const MIN_JPEG_QUALITY = 0.25;
const JPEG_QUALITY_STEP = 0.05;
const FRAME_SENTINEL_RGB = Object.freeze([255, 0, 255]);

function abortError() {
  return new DOMException("Media processing was cancelled.", "AbortError");
}

function throwIfAborted(signal) {
  if (signal?.aborted) throw signal.reason || abortError();
}

function waitForMetadata(video, signal) {
  return new Promise((resolve, reject) => {
    const timer = setTimeout(
      () => finish(new Error("Video metadata could not be decoded within 15 seconds.")),
      METADATA_TIMEOUT_MS
    );
    const finish = (error) => {
      clearTimeout(timer);
      video.removeEventListener("loadedmetadata", onLoaded);
      video.removeEventListener("error", onError);
      signal?.removeEventListener("abort", onAbort);
      if (error) reject(error);
      else resolve();
    };
    const onLoaded = () => finish();
    const onError = () => finish(new Error("The browser could not decode this video's metadata."));
    const onAbort = () => finish(signal.reason || abortError());
    video.addEventListener("loadedmetadata", onLoaded, { once: true });
    video.addEventListener("error", onError, { once: true });
    signal?.addEventListener("abort", onAbort, { once: true });
  });
}

function waitUntilVisible(signal) {
  if (document.visibilityState !== "hidden") return Promise.resolve();
  return new Promise((resolve, reject) => {
    const cleanup = () => {
      document.removeEventListener("visibilitychange", onVisibility);
      signal?.removeEventListener("abort", onAbort);
    };
    const onVisibility = () => {
      if (document.visibilityState === "hidden") return;
      cleanup();
      resolve();
    };
    const onAbort = () => {
      cleanup();
      reject(signal.reason || abortError());
    };
    document.addEventListener("visibilitychange", onVisibility);
    signal?.addEventListener("abort", onAbort, { once: true });
  });
}

async function visibleDelay(delayMs, signal) {
  let remaining = delayMs;
  while (remaining > 0) {
    await waitUntilVisible(signal);
    throwIfAborted(signal);
    const startedAt = performance.now();
    await new Promise((resolve, reject) => {
      let timer;
      const cleanup = () => {
        clearTimeout(timer);
        document.removeEventListener("visibilitychange", onVisibility);
        signal?.removeEventListener("abort", onAbort);
      };
      const finish = () => { cleanup(); resolve(); };
      const onVisibility = () => {
        if (document.visibilityState === "hidden") finish();
      };
      const onAbort = () => { cleanup(); reject(signal.reason || abortError()); };
      timer = setTimeout(finish, remaining);
      document.addEventListener("visibilitychange", onVisibility);
      signal?.addEventListener("abort", onAbort, { once: true });
    });
    remaining -= performance.now() - startedAt;
  }
}

async function doubleAnimationFrame(signal) {
  await waitUntilVisible(signal);
  for (let count = 0; count < 2; count += 1) {
    await new Promise((resolve, reject) => {
      const onAbort = () => {
        cancelAnimationFrame(frameId);
        reject(signal.reason || abortError());
      };
      const frameId = requestAnimationFrame(() => {
        signal?.removeEventListener("abort", onAbort);
        resolve();
      });
      signal?.addEventListener("abort", onAbort, { once: true });
    });
  }
}

function waitForSeek(video, targetTime, signal) {
  return new Promise((resolve, reject) => {
    let remaining = SEEK_TIMEOUT_MS;
    let timer = null;
    let timerStartedAt = 0;
    const cleanup = () => {
      clearTimeout(timer);
      video.removeEventListener("seeked", onSeeked);
      video.removeEventListener("error", onError);
      document.removeEventListener("visibilitychange", onVisibility);
      signal?.removeEventListener("abort", onAbort);
    };
    const finish = (error) => {
      cleanup();
      if (error) reject(error);
      else resolve();
    };
    const startTimer = () => {
      if (document.visibilityState === "hidden" || timer) return;
      timerStartedAt = performance.now();
      timer = setTimeout(() => finish(new Error(`Timed out seeking to ${targetTime.toFixed(3)}s.`)), remaining);
    };
    const pauseTimer = () => {
      if (!timer) return;
      clearTimeout(timer);
      timer = null;
      remaining -= performance.now() - timerStartedAt;
    };
    const onVisibility = () => {
      if (document.visibilityState === "hidden") pauseTimer();
      else if (remaining <= 0) finish(new Error(`Timed out seeking to ${targetTime.toFixed(3)}s.`));
      else startTimer();
    };
    const onSeeked = () => finish();
    const onError = () => finish(new Error(`The browser failed to decode the frame at ${targetTime.toFixed(3)}s.`));
    const onAbort = () => finish(signal.reason || abortError());
    video.addEventListener("seeked", onSeeked, { once: true });
    video.addEventListener("error", onError, { once: true });
    document.addEventListener("visibilitychange", onVisibility);
    signal?.addEventListener("abort", onAbort, { once: true });
    startTimer();
    // Blob URL Media Fragments are unreliable in iOS Safari. Assign currentTime
    // only after loadedmetadata, and keep every seek strictly sequential.
    video.currentTime = targetTime;
  });
}

async function seekWithRetry(video, targetTime, duration, signal) {
  let lastError;
  for (let attempt = 0; attempt < 2; attempt += 1) {
    try {
      const retryNudge = attempt * 0.0001;
      await waitForSeek(video, Math.min(targetTime + retryNudge, Math.max(0.001, duration - 0.0001)), signal);
      return;
    } catch (error) {
      if (error?.name === "AbortError") throw error;
      lastError = error;
      await waitUntilVisible(signal);
    }
  }
  throw new Error(`Repeated seek timeouts prevented native extraction. ${lastError?.message || ""}`.trim());
}

export function drawCenterCrop(context, source, fitMode = "cover") {
  const sourceWidth = source.videoWidth ?? source.naturalWidth ?? source.width;
  const sourceHeight = source.videoHeight ?? source.naturalHeight ?? source.height;
  if (!sourceWidth || !sourceHeight) throw new Error("Decoded media has invalid dimensions.");

  context.fillStyle = "#000000";
  context.fillRect(0, 0, AVI_WIDTH, AVI_HEIGHT);

  if (fitMode === "contain") {
    const scale = Math.min(AVI_WIDTH / sourceWidth, AVI_HEIGHT / sourceHeight);
    const drawWidth = sourceWidth * scale;
    const drawHeight = sourceHeight * scale;
    const drawX = (AVI_WIDTH - drawWidth) / 2;
    const drawY = (AVI_HEIGHT - drawHeight) / 2;
    context.drawImage(
      source,
      0, 0, sourceWidth, sourceHeight,
      drawX, drawY, drawWidth, drawHeight
    );
  } else {
    // "cover" (default crop)
    const scale = Math.max(AVI_WIDTH / sourceWidth, AVI_HEIGHT / sourceHeight);
    const cropWidth = AVI_WIDTH / scale;
    const cropHeight = AVI_HEIGHT / scale;
    const sourceX = (sourceWidth - cropWidth) / 2;
    const sourceY = (sourceHeight - cropHeight) / 2;
    context.drawImage(
      source,
      sourceX, sourceY, cropWidth, cropHeight,
      0, 0, AVI_WIDTH, AVI_HEIGHT
    );
  }
}

export function sampledPixelsAreSentinel(pixels, sentinel = FRAME_SENTINEL_RGB) {
  return pixels.every((pixel) => (
    pixel[0] === sentinel[0]
    && pixel[1] === sentinel[1]
    && pixel[2] === sentinel[2]
  ));
}

function frameStillHasSentinel(context) {
  const points = [
    [0.1, 0.1], [0.5, 0.1], [0.9, 0.1],
    [0.1, 0.5], [0.5, 0.5], [0.9, 0.5],
    [0.1, 0.9], [0.5, 0.9], [0.9, 0.9],
  ];
  const pixels = [];
  for (const [xRatio, yRatio] of points) {
    const x = Math.min(AVI_WIDTH - 1, Math.floor(AVI_WIDTH * xRatio));
    const y = Math.min(AVI_HEIGHT - 1, Math.floor(AVI_HEIGHT * yRatio));
    pixels.push(context.getImageData(x, y, 1, 1).data);
  }
  return sampledPixelsAreSentinel(pixels);
}

function canvasToJpeg(canvas, quality, signal) {
  throwIfAborted(signal);
  return new Promise((resolve, reject) => {
    canvas.toBlob((blob) => {
      if (signal?.aborted) reject(signal.reason || abortError());
      else if (!blob) reject(new Error("The browser's JPEG encoder returned no data."));
      else resolve(blob);
    }, "image/jpeg", quality);
  });
}

function loadImageElement(file, signal) {
  const image = new Image();
  const objectUrl = URL.createObjectURL(file);
  const loaded = new Promise((resolve, reject) => {
    const cleanup = () => {
      image.removeEventListener("load", onLoad);
      image.removeEventListener("error", onError);
      signal?.removeEventListener("abort", onAbort);
    };
    const finish = (error) => {
      cleanup();
      if (error) reject(error);
      else resolve(image);
    };
    const onLoad = () => finish();
    const onError = () => {
      const isHeic = file?.type === "image/heic" || file?.type === "image/heif" || /\.(heic|heif)$/i.test(file?.name || "");
      const message = isHeic
        ? "This browser cannot decode HEIC images natively. Please upload from Safari/iOS or select a JPEG, PNG, or WebP photo."
        : "This browser could not read that image format. Please try a JPEG or PNG photo instead.";
      finish(new Error(message));
    };
    const onAbort = () => finish(signal.reason || abortError());
    image.addEventListener("load", onLoad, { once: true });
    image.addEventListener("error", onError, { once: true });
    signal?.addEventListener("abort", onAbort, { once: true });
    image.src = objectUrl;
  });
  return { image, loaded, objectUrl };
}

export async function encodeStillImage(file, options = {}) {
  const { signal, fitMode = "cover" } = options;
  throwIfAborted(signal);
  let bitmap = null;
  let objectUrl = null;
  let source;

  try {
    if (typeof createImageBitmap === "function") {
      try {
        bitmap = await createImageBitmap(file, { imageOrientation: "from-image" });
        source = bitmap;
      } catch (error) {
        if (signal?.aborted) throw signal.reason || abortError();
      }
    }
    if (!source) {
      const fallback = loadImageElement(file, signal);
      objectUrl = fallback.objectUrl;
      source = await fallback.loaded;
    }
    throwIfAborted(signal);

    const canvas = document.createElement("canvas");
    canvas.width = AVI_WIDTH;
    canvas.height = AVI_HEIGHT;
    const context = canvas.getContext("2d", { alpha: false });
    if (!context) throw new Error("This browser does not provide a 2D canvas encoder.");
    context.imageSmoothingEnabled = true;
    context.imageSmoothingQuality = "high";
    drawCenterCrop(context, source, fitMode);

    let minimumQualityBlob = null;
    for (let candidate = DEFAULT_JPEG_QUALITY; candidate >= MIN_JPEG_QUALITY - 0.001; candidate -= JPEG_QUALITY_STEP) {
      const roundedQuality = Math.round(candidate * 100) / 100;
      const blob = await canvasToJpeg(canvas, roundedQuality, signal);
      minimumQualityBlob = { blob, quality: roundedQuality };
      if (blob.size <= MAX_JPEG_FRAME_BYTES) {
        const bytes = new Uint8Array(await blob.arrayBuffer());
        throwIfAborted(signal);
        return { bytes, quality: roundedQuality };
      }
    }

    throw new Error(
      `The JPEG image was ${minimumQualityBlob.blob.size} bytes at minimum quality, exceeding the `
      + `${MAX_JPEG_FRAME_BYTES / 1024} KiB firmware buffer safety cap.`
    );
  } finally {
    if (objectUrl) URL.revokeObjectURL(objectUrl);
    bitmap?.close?.();
  }
}

export async function encodeFrame(canvas, initialQuality, signal) {
  let minimumQualityBlob = null;
  for (let quality = initialQuality; quality >= MIN_JPEG_QUALITY - 0.001; quality -= JPEG_QUALITY_STEP) {
    const roundedQuality = Math.round(quality * 100) / 100;
    const blob = await canvasToJpeg(canvas, roundedQuality, signal);
    minimumQualityBlob = { blob, quality: roundedQuality };
    if (blob.size <= PLAYBACK_JPEG_FRAME_BUDGET_BYTES) {
      return {
        bytes: new Uint8Array(await blob.arrayBuffer()),
        quality: roundedQuality,
        exceedsPlaybackBudget: false,
      };
    }
  }

  // The playback budget is a throughput target, not a validity constraint.
  // Preserve detail at the quality floor when necessary, but never weaken the
  // separate firmware frame-buffer safety cap.
  if (minimumQualityBlob.blob.size <= MAX_JPEG_FRAME_BYTES) {
    return {
      bytes: new Uint8Array(await minimumQualityBlob.blob.arrayBuffer()),
      quality: minimumQualityBlob.quality,
      exceedsPlaybackBudget: true,
    };
  }
  const error = new Error(
    `A native JPEG frame was ${minimumQualityBlob.blob.size} bytes at minimum quality, exceeding the `
    + `${MAX_JPEG_FRAME_BYTES / 1024} KiB firmware buffer safety cap.`
  );
  throw error;
}

export async function acquireWakeLock() {
  if (!navigator.wakeLock?.request) return null;
  try {
    return await navigator.wakeLock.request("screen");
  } catch {
    return null;
  }
}

export function frameCountForDuration(duration, fps = AVI_FPS) {
  const effectiveFps = Number.isFinite(fps) && fps > 0 ? fps : AVI_FPS;
  return Math.ceil(duration * effectiveFps);
}

export async function transcodeWithCanvas(file, options = {}) {
  const {
    signal,
    onMetadata = () => {},
    onProgress = () => {},
    quality = DEFAULT_JPEG_QUALITY,
    fitMode = "cover",
    fps = AVI_FPS,
  } = options;
  throwIfAborted(signal);
  const effectiveFps = Number.isFinite(fps) && fps > 0 ? fps : AVI_FPS;
  const video = document.createElement("video");
  const canvas = document.createElement("canvas");
  canvas.width = AVI_WIDTH;
  canvas.height = AVI_HEIGHT;
  const context = canvas.getContext("2d", { alpha: false, willReadFrequently: true });
  if (!context) throw new Error("This browser does not provide a 2D canvas encoder.");

  video.preload = "metadata";
  video.muted = true;
  video.playsInline = true;
  video.setAttribute("playsinline", "");
  const objectUrl = URL.createObjectURL(file);
  let wakeLock = null;
  let reacquiringWakeLock = false;
  const onVisibility = async () => {
    if (
      document.visibilityState === "hidden"
      || (wakeLock && !wakeLock.released)
      || reacquiringWakeLock
    ) return;
    reacquiringWakeLock = true;
    wakeLock = await acquireWakeLock();
    reacquiringWakeLock = false;
  };

  try {
    const metadataPromise = waitForMetadata(video, signal);
    video.src = objectUrl;
    await metadataPromise;
    const duration = video.duration;
    if (!Number.isFinite(duration) || duration <= 0) {
      throw new Error("The browser returned an invalid video duration.");
    }
    const totalFrames = frameCountForDuration(duration, effectiveFps);
    await onMetadata({ duration, totalFrames });
    throwIfAborted(signal);
    const frames = [];
    let totalFrameBytes = 0;
    let overBudgetFrames = 0;
    let totalPlaybackBudgetExcessBytes = 0;
    let largestFrameBytes = 0;
    let settleLevel = -1;
    let rollingFrameMs = null;
    const extractionStartedAt = performance.now();
    wakeLock = await acquireWakeLock();
    document.addEventListener("visibilitychange", onVisibility);

    for (let index = 0; index < totalFrames; index += 1) {
      throwIfAborted(signal);
      await waitUntilVisible(signal);
      const frameStartedAt = performance.now();
      const targetTime = index === 0 ? 0.001 : index / effectiveFps;
      await seekWithRetry(video, targetTime, duration, signal);

      let captured = false;
      for (let level = settleLevel; level < SETTLE_DELAYS_MS.length; level += 1) {
        if (level < 0) await doubleAnimationFrame(signal);
        else await visibleDelay(SETTLE_DELAYS_MS[level], signal);
        // Repaint on every attempt so a failed retry cannot inherit pixels from
        // an earlier successful draw. The context is opaque, so compare RGB.
        context.fillStyle = "#ff00ff";
        context.fillRect(0, 0, AVI_WIDTH, AVI_HEIGHT);
        drawCenterCrop(context, video, fitMode);
        if (!frameStillHasSentinel(context)) {
          if (level >= 0) settleLevel = level;
          captured = true;
          break;
        }
      }
      if (!captured) {
        throw new Error(`Repeated blank frames at ${targetTime.toFixed(3)}s prevented native extraction.`);
      }

      const encoded = await encodeFrame(canvas, quality, signal);
      frames.push(encoded.bytes);
      totalFrameBytes += encoded.bytes.byteLength;
      largestFrameBytes = Math.max(largestFrameBytes, encoded.bytes.byteLength);
      if (encoded.exceedsPlaybackBudget) {
        overBudgetFrames += 1;
        totalPlaybackBudgetExcessBytes += encoded.bytes.byteLength - PLAYBACK_JPEG_FRAME_BUDGET_BYTES;
      }
      const frameMs = performance.now() - frameStartedAt;
      rollingFrameMs = rollingFrameMs === null ? frameMs : rollingFrameMs * 0.8 + frameMs * 0.2;
      const framesDone = index + 1;
      onProgress({
        framesDone,
        totalFrames,
        etaMs: Math.max(0, totalFrames - framesDone) * rollingFrameMs,
        elapsedMs: performance.now() - extractionStartedAt,
        quality: encoded.quality,
        averageFrameBytes: totalFrameBytes / framesDone,
        totalFrameBytes,
        overBudgetFrames,
        totalPlaybackBudgetExcessBytes,
      });
    }

    return {
      bytes: muxMjpegAvi(frames, effectiveFps),
      duration,
      frameCount: totalFrames,
      overBudgetFrameCount: overBudgetFrames,
      averageFrameBytes: totalFrameBytes / totalFrames,
      playbackBudget: {
        targetBytes: PLAYBACK_JPEG_FRAME_BUDGET_BYTES,
        overBudgetFrames,
        totalPlaybackBudgetExcessBytes,
        averageFrameBytes: totalFrameBytes / totalFrames,
        largestFrameBytes,
      },
    };
  } finally {
    document.removeEventListener("visibilitychange", onVisibility);
    await wakeLock?.release().catch(() => {});
    video.pause();
    video.removeAttribute("src");
    video.load();
    URL.revokeObjectURL(objectUrl);
  }
}
