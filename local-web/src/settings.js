// IANA zone of this browser (e.g. "America/New_York"); the board maps it to its own rules (DST included).
function browserTimeZone() {
  try {
    return Intl.DateTimeFormat().resolvedOptions().timeZone || "";
  } catch {
    return "";
  }
}

async function autoSyncTimeWithDevice() {
  try {
    const clientEpoch = Math.floor(Date.now() / 1000);
    await fetch("/api/system/time", {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify({ epoch: clientEpoch, timeZone: browserTimeZone() }),
    });
  } catch {}
}

const elements = {
  tabs: {
    library: document.querySelector("#libraryTab"),
    upload: document.querySelector("#uploadTab"),
    settings: document.querySelector("#settingsTab"),
  },
  panels: {
    library: document.querySelector("#libraryPanel"),
    upload: document.querySelector("#uploadPanel"),
    settings: document.querySelector("#settingsPanel"),
  },
  libraryGate: document.querySelector("#libraryGate"),
  libraryContent: document.querySelector("#libraryContent"),
  uploadGate: document.querySelector("#uploadGate"),
  uploadForm: document.querySelector("#uploadForm"),
  videoInput: document.querySelector("#videoInput"),
  startButton: document.querySelector("#startButton"),
  notice: document.querySelector("#settingsNotice"),
  signal: document.querySelector("#connectionSignal"),
  hostLabel: document.querySelector("#hostLabel"),
  mobileConnectionLabel: document.querySelector(".connection-mobile-label"),
  brightness: document.querySelector("#brightnessInput"),
  brightnessValue: document.querySelector("#brightnessValue"),
  imageDuration: document.querySelector("#imageDurationInput"),
  imageDurationValue: document.querySelector("#imageDurationValue"),
  nightModeToggle: document.querySelector("#nightModeToggle"),
  nightModeBody: document.querySelector("#nightModeBody"),
  nightStartHour: document.querySelector("#nightStartHour"),
  nightEndHour: document.querySelector("#nightEndHour"),
  nightBrightness: document.querySelector("#nightBrightnessInput"),
  nightBrightnessValue: document.querySelector("#nightBrightnessValue"),
  nightTimelineTrack: document.querySelector("#nightTimelineTrack"),
  nightTimelineSummary: document.querySelector("#nightTimelineSummary"),
  syncTimeBtn: document.querySelector("#syncTimeBtn"),
  deviceClockText: document.querySelector("#deviceClockText"),
  mastheadTime: document.querySelector("#mastheadTime"),
  mastheadTz: document.querySelector("#mastheadTz"),
  nightActiveStatus: document.querySelector("#nightActiveStatus"),
  themeControls: document.querySelector("#themeControls"),
  playModeControl: document.querySelector("#playModeControl"),
  sortControl: document.querySelector("#sortControl"),
  transitionControl: document.querySelector("#transitionControl"),
  videoCount: document.querySelector("#videoCount") || document.querySelector("#videoCountValue"),
  sdStatus: document.querySelector("#sdStatus") || document.querySelector("#sdStatusValue"),
  firmwareVersion: document.querySelector("#firmwareVersion") || document.querySelector("#firmwareValue"),
  linkStatus: document.querySelector("#linkStatus"),
  refresh: document.querySelector("#refreshSettings"),
  reset: document.querySelector("#resetButton"),
};

const themeRoles = ["accent", "text", "dim"];
const themeElements = Object.fromEntries(themeRoles.map((role) => [role, {
  hex: document.querySelector(`#${role}Hex`),
  picker: document.querySelector(`#${role}Picker`),
  swatch: document.querySelector(`#${role}Swatch`),
  field: document.querySelector(`.color-field[data-role="${role}"]`),
}]));

let activeTab = null;
let latestSdStatus = null;
let mediaState = "idle";
const MEDIA_LOAD_TIMEOUT_MS = 10000;
let currentBrightness = null;
let currentImageDuration = null;
let currentSleepTimeout = 0;
let currentNightEnabled = false;
let currentNightStart = 22;
let currentNightEnd = 7;
let currentNightBrightness = 10;
let currentPlayMode = null;
let currentSortOrder = null;
let currentTransitionEffect = "slide";
let isDraggingBrightness = false;
let isDraggingImageDuration = false;
let isDraggingNightBrightness = false;
let deviceHour = new Date().getHours();
let deviceTzOffset = 0;

const interaction = {
  brightness: false,
  imageDuration: false,
  accent: false,
  text: false,
  dim: false,
  playMode: false,
  sort: false,
  transition: false,
  sleepTimeout: false,
  nightMode: false,
};
const lastSubmittedColor = { accent: null, text: null, dim: null };
const throttles = new Map();
const POLL_INTERVAL_MS = 1500;
const LIVE_THROTTLE_MS = 125;
const RESET_WINDOW_MS = 4000;
let resetTimer = null;
let resetArmed = false;
let hasLoaded = false;
let pollInFlight = false;
let noticeTimer = null;

const connectionHost = location.host || "framini.local";
elements.hostLabel.textContent = connectionHost;
elements.mobileConnectionLabel.textContent = connectionHost;

function setNotice(message, state = "") {
  elements.notice.textContent = message;
  elements.notice.dataset.state = state;
}

function flashNotice(message, state = "") {
  setNotice(message, state);
  if (noticeTimer) clearTimeout(noticeTimer);
  noticeTimer = setTimeout(() => {
    setNotice("Settings link active. Changes apply immediately.");
  }, 4000);
}

function updateConnectionStatus(connected) {
  if (elements.signal) {
    elements.signal.classList.toggle("is-live", connected);
    elements.signal.classList.toggle("is-offline", !connected);
  }
  if (elements.linkStatus) elements.linkStatus.textContent = connected ? "Online" : "Offline";
}

function setMediaGates(title, copy, state = "", canReload = false) {
  for (const gate of [elements.libraryGate, elements.uploadGate]) {
    gate.dataset.state = state;
    gate.querySelector(".gate-mark").textContent = state === "error" ? "!" : "//";
    gate.querySelector(".gate-title").textContent = title;
    gate.querySelector(".gate-copy").textContent = copy;
    gate.querySelector(".media-reload").hidden = !canReload;
  }
}

function renderMediaAvailability() {
  const sdStatus = latestSdStatus;
  const isAvailable = sdStatus === "mounted" && mediaState === "ready";
  const processing = elements.uploadForm.dataset.processing === "true";
  elements.libraryGate.hidden = isAvailable;
  elements.libraryContent.hidden = !isAvailable;
  elements.uploadGate.hidden = isAvailable;
  // Preserve the queue and keep Cancel accessible during a transient SD lock.
  elements.uploadForm.hidden = !isAvailable && !processing;
  elements.uploadForm.dataset.available = String(isAvailable);
  elements.videoInput.disabled = !isAvailable || processing;
  elements.startButton.disabled = !processing &&
    (!isAvailable || elements.uploadForm.dataset.hasSelection !== "true");
  if (isAvailable) return;
  if (sdStatus === "offline") {
    setMediaGates("Device unavailable", "Reconnect to the device's local network. This page will retry automatically.", "error", true);
    return;
  }
  if (sdStatus === "busy") {
    setMediaGates(
      "SD card busy",
      "The device is currently reading or writing to the SD card. Try again in a moment.",
      "busy"
    );
    return;
  }
  if (sdStatus === "write_protected") {
    setMediaGates(
      "SD card is write-protected",
      "Flip the lock switch on the SD card adapter to enable uploads and catalog updates.",
      "error"
    );
    return;
  }
  if (sdStatus === "mount_failed" || sdStatus === "uninitialized") {
    setMediaGates(
      "No SD card detected (or card unreadable)",
      "Insert an SD card, or check that it is formatted FAT32/exFAT. Upload and video browsing are unavailable until the card can be mounted.",
      "error"
    );
    return;
  }
  if (sdStatus !== "mounted") {
    setMediaGates("Checking SD card", "Reading the device state before enabling media tools.");
  } else if (mediaState === "error") {
    setMediaGates("Media tools could not load", "Reload the interface to retry. Device Settings remain available. If this persists, reinstall the latest Framini firmware.", "error", true);
  } else {
    setMediaGates("Loading media tools", "Preparing the upload and library controls from this device's firmware.");
  }
}

function loadMediaTools() {
  if (mediaState !== "idle") return;
  mediaState = "loading";
  const timer = setTimeout(() => {
    if (mediaState === "loading") {
      mediaState = "error";
      renderMediaAvailability();
    }
  }, MEDIA_LOAD_TIMEOUT_MS);
  // Navigation is already initialized; a failed import cannot disable tabs.
  import("./app.js").then(() => {
    clearTimeout(timer);
    mediaState = "ready";
    renderMediaAvailability();
  }).catch(() => {
    clearTimeout(timer);
    mediaState = "error";
    renderMediaAvailability();
  });
}

function updateLibraryAvailability(sdStatus) {
  latestSdStatus = sdStatus;
  if (sdStatus === "mounted" && activeTab !== "settings") loadMediaTools();
  renderMediaAvailability();
}

document.addEventListener("framini:upload-state", renderMediaAvailability);
for (const button of document.querySelectorAll(".media-reload")) {
  button.addEventListener("click", () => location.reload());
}

function activateTab(name, { updatePath = true } = {}) {
  activeTab = name;
  const tabNames = ["library", "upload", "settings"];
  for (const tabName of tabNames) {
    if (!elements.tabs[tabName] || !elements.panels[tabName]) continue;
    const selected = tabName === name;
    elements.tabs[tabName].setAttribute("aria-selected", String(selected));
    elements.tabs[tabName].classList.toggle("is-active", selected);
    elements.tabs[tabName].tabIndex = selected ? 0 : -1;
    elements.panels[tabName].hidden = !selected;
  }
  const titles = {
    library: "FRAMINI // Media Library",
    upload: "FRAMINI // Upload & Convert",
    settings: "FRAMINI // Device Settings",
  };
  document.title = titles[name] || "FRAMINI";
  if (updatePath) {
    const paths = {
      settings: "/settings",
      upload: "/upload",
      library: "/",
    };
    const path = paths[name] || "/";
    history.replaceState(null, "", `${path}${location.search}${location.hash}`);
  }
  if (name === "library" || name === "upload") updateLibraryAvailability(latestSdStatus);
}

const tabKeys = ["library", "upload", "settings"];
for (let i = 0; i < tabKeys.length; i++) {
  const name = tabKeys[i];
  if (!elements.tabs[name]) continue;
  elements.tabs[name].addEventListener("click", () => activateTab(name));
  elements.tabs[name].addEventListener("keydown", (event) => {
    if (!["ArrowLeft", "ArrowRight", "Home", "End"].includes(event.key)) return;
    event.preventDefault();
    let targetIndex = i;
    if (event.key === "ArrowLeft") targetIndex = (i - 1 + tabKeys.length) % tabKeys.length;
    else if (event.key === "ArrowRight") targetIndex = (i + 1) % tabKeys.length;
    else if (event.key === "Home") targetIndex = 0;
    else if (event.key === "End") targetIndex = tabKeys.length - 1;
    const target = tabKeys[targetIndex];
    activateTab(target);
    elements.tabs[target]?.focus();
  });
}

function setControlsEnabled(enabled) {
  elements.brightness.disabled = !enabled;
  elements.imageDuration.disabled = !enabled;
  elements.themeControls.disabled = !enabled;
  elements.playModeControl.disabled = !enabled;
  elements.sortControl.disabled = !enabled;
  if (elements.transitionControl) elements.transitionControl.disabled = !enabled;
  elements.reset.disabled = !enabled;
}

function normalizeHex(value) {
  const normalized = String(value ?? "").trim().replace(/^#/, "").toUpperCase();
  return /^[0-9A-F]{6}$/.test(normalized) ? normalized : null;
}

function updateBrightness(value) {
  const numeric = Math.max(0, Math.min(100, Number(value)));
  elements.brightness.value = String(numeric);
  elements.brightnessValue.textContent = `${Math.round(numeric)}%`;
  elements.brightness.style.setProperty("--range-fill", `${numeric}%`);
}

function updateImageDuration(value) {
  const numeric = Math.max(1, Math.min(60, Math.round(Number(value))));
  elements.imageDuration.value = String(numeric);
  elements.imageDurationValue.textContent = `${numeric}s`;
  elements.imageDuration.style.setProperty("--range-fill", `${((numeric - 1) / 59) * 100}%`);
}

function updateTheme(role, color) {
  const normalized = normalizeHex(color);
  if (!normalized) return;
  const controls = themeElements[role];
  controls.hex.value = normalized;
  controls.picker.value = `#${normalized.toLowerCase()}`;
  controls.swatch.style.setProperty("--swatch-color", `#${normalized}`);
  controls.field.classList.remove("is-invalid");
}

function updateRadio(name, value) {
  const radio = document.querySelector(`input[name="${name}"][value="${value}"]`);
  if (radio) radio.checked = true;
}

function updateSleepTimeout(minutes) {
  const minNum = Number(minutes) || 0;
  const pills = document.querySelectorAll("#sleepTimeoutPills .sleep-pill");
  pills.forEach((pill) => {
    const pillMinutes = Number(pill.dataset.minutes) || 0;
    pill.classList.toggle("active", pillMinutes === minNum);
  });
}

let cachedSettings = null;

function updateClockDisplays() {
  const now = new Date();
  const timeStr = now.toLocaleTimeString([], { hour: "2-digit", minute: "2-digit" });
  
  let tzShort = "";
  try {
    const parts = new Intl.DateTimeFormat('en-US', { timeZoneName: 'short' }).formatToParts(now);
    const tzPart = parts.find(p => p.type === 'timeZoneName');
    tzShort = tzPart ? tzPart.value : "";
  } catch {
    tzShort = "";
  }

  const offsetMin = -now.getTimezoneOffset();
  const offsetH = Math.trunc(offsetMin / 60);
  const offsetM = Math.abs(offsetMin % 60);
  const offsetStr = `UTC${offsetH >= 0 ? `+${offsetH}` : offsetH}${offsetM !== 0 ? `:${String(offsetM).padStart(2, '0')}` : ''}`;

  if (elements.mastheadTime) {
    elements.mastheadTime.textContent = timeStr;
  }
  if (elements.mastheadTz) {
    elements.mastheadTz.textContent = tzShort ? `${tzShort} (${offsetStr})` : offsetStr;
  }

  if (elements.deviceClockText) {
    elements.deviceClockText.textContent = `Clock: ${timeStr} · ${offsetStr}`;
  }

  if (cachedSettings && elements.nightActiveStatus) {
    const currentHour = now.getHours();
    const enabled = Boolean(cachedSettings.nightModeEnabled);
    const startH = Number(cachedSettings.nightStartHour) || 22;
    const endH = Number(cachedSettings.nightEndHour) || 7;
    let isNight = false;
    if (enabled) {
      if (startH > endH) {
        isNight = currentHour >= startH || currentHour < endH;
      } else if (startH < endH) {
        isNight = currentHour >= startH && currentHour < endH;
      }
    }
    elements.nightActiveStatus.textContent = isNight ? "🌙 Night active" : "☀️ Daytime";
    elements.nightActiveStatus.classList.toggle("is-night", isNight);
  }
}

function updateNightMode(settings) {
  cachedSettings = settings;
  if (elements.nightModeToggle) {
    elements.nightModeToggle.checked = Boolean(settings.nightModeEnabled);
  }
  if (elements.nightModeBody) {
    elements.nightModeBody.classList.toggle("is-disabled", !settings.nightModeEnabled);
  }
  if (elements.nightStartHour && settings.nightStartHour !== undefined) {
    elements.nightStartHour.value = String(settings.nightStartHour);
  }
  if (elements.nightEndHour && settings.nightEndHour !== undefined) {
    elements.nightEndHour.value = String(settings.nightEndHour);
  }
  if (elements.nightBrightness && settings.nightBrightness !== undefined) {
    elements.nightBrightness.value = String(settings.nightBrightness);
    if (elements.nightBrightnessValue) {
      elements.nightBrightnessValue.textContent = `${settings.nightBrightness}%`;
    }
  }
  const startH = Number(settings.nightStartHour ?? (elements.nightStartHour?.value || 22));
  const endH = Number(settings.nightEndHour ?? (elements.nightEndHour?.value || 7));
  renderNightTimeline(startH, endH, Boolean(settings.nightModeEnabled));
  updateClockDisplays();
}

function applySnapshot(settings) {
  if (!interaction.brightness) updateBrightness(settings.brightness);
  if (!interaction.imageDuration) updateImageDuration(settings.imageDuration);
  if (!interaction.sleepTimeout) updateSleepTimeout(settings.sleepTimeout);
  if (!interaction.nightMode) updateNightMode(settings);
  for (const role of themeRoles) {
    if (!interaction[role]) {
      updateTheme(role, settings[role]);
      if (lastSubmittedColor[role]) {
        const submittedColor = lastSubmittedColor[role];
        lastSubmittedColor[role] = null;
        if (normalizeHex(settings[role]) === normalizeHex(submittedColor)) {
          flashNotice(`${role} color saved.`);
        } else {
          const roleLabel = role[0].toUpperCase() + role.slice(1);
          flashNotice(`${roleLabel} color adjusted for readability/contrast.`);
        }
      }
    }
  }
  updateActivePresetPill(settings.accent, settings.text, settings.dim);
  if (!interaction.playMode) updateRadio("playMode", settings.playMode);
  if (!interaction.sort) updateRadio("sortOrder", settings.sortDescending ? "descending" : "ascending");
  if (!interaction.transition) updateRadio("transitionEffect", settings.transition || "slide");
  elements.videoCount.textContent = String(settings.videoCount ?? "—");
  const sdLabels = {
    mounted: "Mounted",
    busy: "Busy",
    write_protected: "Write-protected",
    mount_failed: "Not detected or unreadable",
    uninitialized: "Not detected or unreadable",
  };
  elements.sdStatus.textContent = sdLabels[settings.sdStatus] || "Unknown";
  elements.firmwareVersion.textContent = String(settings.firmwareVersion ?? "—");
  updateLibraryAvailability(settings.sdStatus);
}

async function parseResponse(response) {
  let body = null;
  try {
    body = await response.json();
  } catch {
    if (response.ok) throw new Error("Device returned an invalid response.");
  }
  if (!response.ok) {
    const error = new Error(body?.error || `Device request failed (HTTP ${response.status}).`);
    error.status = response.status;
    throw error;
  }
  return body;
}

async function postSettings(path, payload) {
  try {
    const response = await fetch(path, {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify(payload),
    });
    return await parseResponse(response);
  } catch (error) {
    if (error.status === 503) {
      flashNotice("Settings are busy — try again in a moment.", "warning");
    } else {
      setConnected(false);
      flashNotice(error.message || "Could not reach device settings.", "error");
    }
    throw error;
  }
}

function sendLive(key, send) {
  const existing = throttles.get(key);
  if (!existing) {
    send().catch(() => {});
    const state = { timer: null, queued: null };
    state.timer = setTimeout(() => flushThrottle(key), LIVE_THROTTLE_MS);
    throttles.set(key, state);
    return;
  }
  existing.queued = send;
}

function flushThrottle(key) {
  const state = throttles.get(key);
  if (!state) return;
  if (state.queued) {
    const send = state.queued;
    state.queued = null;
    send().catch(() => {});
    state.timer = setTimeout(() => flushThrottle(key), LIVE_THROTTLE_MS);
  } else {
    throttles.delete(key);
  }
}

function cancelThrottle(key) {
  const state = throttles.get(key);
  if (!state) return;
  clearTimeout(state.timer);
  throttles.delete(key);
}

async function loadSettings({ initial = false, announce = false } = {}) {
  if (pollInFlight) return;
  pollInFlight = true;
  const controller = new AbortController();
  const timeout = setTimeout(() => controller.abort(), MEDIA_LOAD_TIMEOUT_MS);
  try {
    const response = await fetch("/api/settings", { headers: { Accept: "application/json" }, cache: "no-store", signal: controller.signal });
    const settings = await parseResponse(response);
    applySnapshot(settings);
    document.getElementById("networkPanel").hidden = settings.hotspot !== true;
    hasLoaded = true;
    setControlsEnabled(true);
    updateConnectionStatus(true);
    if (initial) setNotice("Settings link active. Changes apply immediately.", "success");
    else if (announce) flashNotice("Device state refreshed.");
  } catch (error) {
    updateConnectionStatus(false);
    updateLibraryAvailability("offline");
    setControlsEnabled(false);
    if (initial) {
      setNotice(`Unable to load device settings: ${error.message}`, "error");
    } else if (announce) {
      flashNotice(`Refresh failed: ${error.message}`, "error");
    }
  } finally {
    clearTimeout(timeout);
    pollInFlight = false;
  }
}

elements.brightness.addEventListener("pointerdown", () => { interaction.brightness = true; });
elements.brightness.addEventListener("focus", () => { interaction.brightness = true; });
elements.brightness.addEventListener("input", () => {
  interaction.brightness = true;
  const value = Number(elements.brightness.value);
  updateBrightness(value);
  sendLive("brightness", () => postSettings("/api/settings/brightness", { value, persist: false }));
});
elements.brightness.addEventListener("change", () => {
  const value = Number(elements.brightness.value);
  cancelThrottle("brightness");
  postSettings("/api/settings/brightness", { value, persist: true })
    .then(() => flashNotice("Brightness saved."))
    .catch(() => {})
    .finally(() => { interaction.brightness = false; });
});
elements.brightness.addEventListener("blur", () => { interaction.brightness = false; });

elements.imageDuration.addEventListener("pointerdown", () => { interaction.imageDuration = true; });
elements.imageDuration.addEventListener("focus", () => { interaction.imageDuration = true; });
elements.imageDuration.addEventListener("input", () => {
  interaction.imageDuration = true;
  const value = Number(elements.imageDuration.value);
  updateImageDuration(value);
  sendLive("imageDuration", () => postSettings("/api/settings/image-duration", { value, persist: false }));
});
elements.imageDuration.addEventListener("change", () => {
  const value = Number(elements.imageDuration.value);
  cancelThrottle("imageDuration");
  postSettings("/api/settings/image-duration", { value, persist: true })
    .then(() => flashNotice("Image duration saved."))
    .catch(() => {})
    .finally(() => { interaction.imageDuration = false; });
});
elements.imageDuration.addEventListener("blur", () => { interaction.imageDuration = false; });

for (const role of themeRoles) {
  const controls = themeElements[role];
  controls.hex.addEventListener("focus", () => { interaction[role] = true; });
  controls.hex.addEventListener("input", () => {
    interaction[role] = true;
    const color = normalizeHex(controls.hex.value);
    controls.field.classList.toggle("is-invalid", !color);
    if (color) {
      controls.picker.value = `#${color.toLowerCase()}`;
      controls.swatch.style.setProperty("--swatch-color", `#${color}`);
    }
  });
  controls.hex.addEventListener("change", () => {
    const color = normalizeHex(controls.hex.value);
    if (!color) {
      controls.field.classList.add("is-invalid");
      flashNotice(`${role} must be a six-digit RGB hex value.`, "error");
      return;
    }
    updateTheme(role, color);
    updateActivePresetPill(themeElements.accent.hex.value, themeElements.text.hex.value, themeElements.dim.hex.value);
    lastSubmittedColor[role] = color;
    postSettings("/api/settings/theme", { role, color, persist: true })
      .catch(() => {
        if (lastSubmittedColor[role] === color) lastSubmittedColor[role] = null;
      })
      .finally(() => { interaction[role] = false; });
  });
  controls.hex.addEventListener("blur", () => {
    if (!controls.field.classList.contains("is-invalid")) interaction[role] = false;
  });
  controls.picker.addEventListener("pointerdown", () => { interaction[role] = true; });
  controls.picker.addEventListener("input", () => {
    interaction[role] = true;
    const color = normalizeHex(controls.picker.value);
    updateTheme(role, color);
    updateActivePresetPill(themeElements.accent.hex.value, themeElements.text.hex.value, themeElements.dim.hex.value);
    sendLive(role, () => postSettings("/api/settings/theme", { role, color, persist: false }));
  });
  controls.picker.addEventListener("change", () => {
    const color = normalizeHex(controls.picker.value);
    updateTheme(role, color);
    updateActivePresetPill(themeElements.accent.hex.value, themeElements.text.hex.value, themeElements.dim.hex.value);
    cancelThrottle(role);
    lastSubmittedColor[role] = color;
    postSettings("/api/settings/theme", { role, color, persist: true })
      .catch(() => {
        if (lastSubmittedColor[role] === color) lastSubmittedColor[role] = null;
      })
      .finally(() => { interaction[role] = false; });
  });
}

document.querySelectorAll('input[name="playMode"]').forEach((radio) => {
  radio.addEventListener("change", () => {
    if (!radio.checked) return;
    interaction.playMode = true;
    postSettings("/api/settings/play-mode", { mode: radio.value })
      .then(() => flashNotice("Play mode updated."))
      .catch(() => {})
      .finally(() => { interaction.playMode = false; });
  });
});

document.querySelectorAll('input[name="sortOrder"]').forEach((radio) => {
  radio.addEventListener("change", () => {
    if (!radio.checked) return;
    interaction.sort = true;
    postSettings("/api/settings/sort", { descending: radio.value === "descending" })
      .then(() => flashNotice("Sort order updated."))
      .catch(() => {})
      .finally(() => { interaction.sort = false; });
  });
});

document.querySelectorAll('input[name="transitionEffect"]').forEach((radio) => {
  radio.addEventListener("change", () => {
    if (!radio.checked) return;
    interaction.transition = true;
    postSettings("/api/settings/transition", { effect: radio.value, persist: true })
      .then(() => flashNotice("Transition effect saved."))
      .catch(() => {})
      .finally(() => { interaction.transition = false; });
  });
});

function disarmReset() {
  clearTimeout(resetTimer);
  resetTimer = null;
  resetArmed = false;
  elements.reset.classList.remove("is-armed");
  elements.reset.textContent = "Reset to defaults";
}

elements.reset.addEventListener("click", async () => {
  if (!resetArmed) {
    resetArmed = true;
    elements.reset.classList.add("is-armed");
    elements.reset.textContent = "Are you sure? Click to confirm";
    resetTimer = setTimeout(disarmReset, RESET_WINDOW_MS);
    return;
  }
  disarmReset();
  elements.reset.disabled = true;
  try {
    await postSettings("/api/settings/reset", { confirm: true });
    flashNotice("Defaults restored.");
    await loadSettings();
  } catch {
    // postSettings already surfaced the actionable message.
  } finally {
    elements.reset.disabled = false;
  }
});

function updateActivePresetPill(accent, text, dim) {
  const normAccent = normalizeHex(accent);
  const normText = normalizeHex(text);
  const normDim = normalizeHex(dim);

  document.querySelectorAll(".preset-pill").forEach((btn) => {
    const btnAccent = normalizeHex(btn.dataset.accent);
    const btnText = normalizeHex(btn.dataset.text);
    const btnDim = normalizeHex(btn.dataset.dim);

    const isMatch = Boolean(normAccent) && btnAccent === normAccent &&
      (!btnText || btnText === normText) &&
      (!btnDim || btnDim === normDim);

    btn.classList.toggle("is-active", Boolean(isMatch));
  });
}

async function applyThemePreset(accent, text, dim) {
  updateActivePresetPill(accent, text, dim);
  const updates = [];
  if (accent) {
    updateTheme("accent", accent);
    lastSubmittedColor.accent = accent;
    updates.push(postSettings("/api/settings/theme", { role: "accent", color: accent, persist: true }));
  }
  if (text) {
    updateTheme("text", text);
    lastSubmittedColor.text = text;
    updates.push(postSettings("/api/settings/theme", { role: "text", color: text, persist: true }));
  }
  if (dim) {
    updateTheme("dim", dim);
    lastSubmittedColor.dim = dim;
    updates.push(postSettings("/api/settings/theme", { role: "dim", color: dim, persist: true }));
  }
  try {
    await Promise.all(updates);
    flashNotice("Theme preset applied.");
  } catch {
    flashNotice("Could not apply preset.", "error");
  }
}

document.querySelectorAll(".theme-preset-pills .preset-pill:not(.sleep-pill)").forEach((btn) => {
  btn.addEventListener("click", () => {
    const accent = btn.dataset.accent;
    const text = btn.dataset.text;
    const dim = btn.dataset.dim;
    if (accent) applyThemePreset(accent, text, dim);
  });
});

document.querySelectorAll("#sleepTimeoutPills .sleep-pill").forEach((pill) => {
  pill.addEventListener("click", async () => {
    interaction.sleepTimeout = true;
    const minutes = Number(pill.dataset.minutes) || 0;
    updateSleepTimeout(minutes);
    try {
      await postSettings("/api/settings/sleep-timeout", { minutes, persist: true });
      const label = minutes === 0 ? "Display sleep disabled (Always On)." : `Display sleep timer set to ${minutes} min.`;
      flashNotice(label);
    } catch (err) {
      console.error(err);
      flashNotice("Could not update sleep timer.", "error");
    } finally {
      interaction.sleepTimeout = false;
    }
  });
});

// Night Mode & Dimming Schedule Management
function formatHour12(h) {
  const period = h >= 12 ? "PM" : "AM";
  const displayH = h % 12 === 0 ? 12 : h % 12;
  return `${displayH}:00 ${period}`;
}

function renderNightTimeline(startH, endH, isEnabled) {
  if (!elements.nightTimelineTrack) return;
  elements.nightTimelineTrack.innerHTML = "";
  const nowHour = new Date().getHours();

  let durationHours = 0;
  if (startH > endH) {
    durationHours = (24 - startH) + endH;
  } else if (startH < endH) {
    durationHours = endH - startH;
  }

  if (elements.nightTimelineSummary) {
    elements.nightTimelineSummary.textContent = isEnabled
      ? `Active: ${formatHour12(startH)} → ${formatHour12(endH)} (${durationHours} hours)`
      : "Night schedule is currently disabled";
  }

  for (let h = 0; h < 24; h++) {
    const block = document.createElement("button");
    block.type = "button";
    block.className = "timeline-hour";
    block.dataset.hour = String(h);

    let isNight = false;
    if (isEnabled) {
      if (startH > endH) {
        isNight = h >= startH || h < endH;
      } else if (startH < endH) {
        isNight = h >= startH && h < endH;
      }
    }

    if (isNight) block.classList.add("is-night-hour");
    else block.classList.add("is-day-hour");

    if (h === nowHour) block.classList.add("is-current-hour");

    block.title = `${String(h).padStart(2, "0")}:00 (${formatHour12(h)}) · ${isNight ? "🌙 Dimmed Night" : "☀️ Normal Day"}`;
    block.addEventListener("click", () => {
      if (elements.nightStartHour) {
        elements.nightStartHour.value = String(h);
        if (elements.nightModeToggle) elements.nightModeToggle.checked = true;
        saveNightMode();
      }
    });

    elements.nightTimelineTrack.appendChild(block);
  }

  // Update preset pills active highlight
  document.querySelectorAll(".night-preset-pill").forEach((pill) => {
    const pStart = Number(pill.dataset.start);
    const pEnd = Number(pill.dataset.end);
    const isMatching = isEnabled && startH === pStart && endH === pEnd;
    pill.classList.toggle("is-active", isMatching);
  });
}

function populateHourSelects() {
  const selects = [elements.nightStartHour, elements.nightEndHour];
  selects.forEach((sel) => {
    if (!sel) return;
    sel.innerHTML = "";
    for (let h = 0; h < 24; h++) {
      const opt = document.createElement("option");
      opt.value = String(h);
      const period = h >= 12 ? "PM" : "AM";
      const displayHour = h % 12 === 0 ? 12 : h % 12;
      const pad24 = String(h).padStart(2, "0");
      opt.textContent = `${pad24}:00 (${displayHour}:00 ${period})`;
      sel.appendChild(opt);
    }
  });
}
populateHourSelects();

async function saveNightMode() {
  interaction.nightMode = true;
  const enabled = Boolean(elements.nightModeToggle?.checked);
  const startHour = Number(elements.nightStartHour?.value) || 22;
  const endHour = Number(elements.nightEndHour?.value) || 7;
  const nightBrightness = Number(elements.nightBrightness?.value) || 10;
  const clientEpoch = Math.floor(Date.now() / 1000);

  if (elements.nightModeBody) {
    elements.nightModeBody.classList.toggle("is-disabled", !enabled);
  }
  renderNightTimeline(startHour, endHour, enabled);

  try {
    await postSettings("/api/settings/night-mode", {
      enabled,
      startHour,
      endHour,
      nightBrightness,
      timeZone: browserTimeZone(),
      clientEpoch,
      persist: true,
    });
    flashNotice(enabled ? `Night schedule enabled (${formatHour12(startHour)} → ${formatHour12(endHour)}).` : "Night schedule disabled.");
  } catch (err) {
    console.error(err);
    flashNotice("Could not save night schedule.", "error");
  } finally {
    interaction.nightMode = false;
  }
}

if (elements.nightModeToggle) {
  elements.nightModeToggle.addEventListener("change", saveNightMode);
}
if (elements.nightStartHour) {
  elements.nightStartHour.addEventListener("change", saveNightMode);
}
if (elements.nightEndHour) {
  elements.nightEndHour.addEventListener("change", saveNightMode);
}
if (elements.nightBrightness) {
  elements.nightBrightness.addEventListener("input", () => {
    interaction.nightMode = true;
    if (elements.nightBrightnessValue) {
      elements.nightBrightnessValue.textContent = `${elements.nightBrightness.value}%`;
    }
  });
  elements.nightBrightness.addEventListener("change", saveNightMode);
}

document.querySelectorAll(".night-preset-pill").forEach((pill) => {
  pill.addEventListener("click", () => {
    const start = Number(pill.dataset.start);
    const end = Number(pill.dataset.end);
    if (elements.nightStartHour) elements.nightStartHour.value = String(start);
    if (elements.nightEndHour) elements.nightEndHour.value = String(end);
    if (elements.nightModeToggle) elements.nightModeToggle.checked = true;
    saveNightMode();
  });
});

if (elements.syncTimeBtn) {
  elements.syncTimeBtn.addEventListener("click", async () => {
    try {
      const clientEpoch = Math.floor(Date.now() / 1000);
      await postSettings("/api/system/time", { epoch: clientEpoch, timeZone: browserTimeZone() });
      await saveNightMode();
      flashNotice("Device clock and timezone synchronized with browser.");
    } catch (e) {
      console.error(e);
      flashNotice("Clock sync failed.", "error");
    }
  });
}

// Custom Theme Management (Synced with ESP32 SD Card /themes.json)
const CUSTOM_THEMES_STORAGE_KEY = "videoplayer_custom_themes_v1";
let customThemesCache = [];

async function fetchCustomThemes() {
  try {
    const res = await fetch("/api/themes");
    if (res.ok) {
      const data = await res.json();
      if (Array.isArray(data.themes)) {
        customThemesCache = data.themes;
        // If SD card was empty, check if we can migrate local legacy themes
        if (customThemesCache.length === 0) {
          const local = getLocalBackupThemes();
          if (local.length > 0) {
            for (const th of local) {
              await postThemeSave(th);
            }
          }
        }
        renderCustomThemes();
        return;
      }
    }
  } catch (err) {
    console.warn("Could not fetch themes from device:", err);
  }
  // Fallback to local backup if offline
  customThemesCache = getLocalBackupThemes();
  renderCustomThemes();
}

function getLocalBackupThemes() {
  try {
    const raw = localStorage.getItem(CUSTOM_THEMES_STORAGE_KEY);
    return raw ? JSON.parse(raw) : [];
  } catch {
    return [];
  }
}

function saveLocalBackupThemes(themes) {
  try {
    localStorage.setItem(CUSTOM_THEMES_STORAGE_KEY, JSON.stringify(themes));
  } catch {}
}

async function postThemeSave(themeObj) {
  try {
    const res = await fetch("/api/themes/save", {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify(themeObj),
    });
    if (res.ok) {
      const data = await res.json();
      if (Array.isArray(data.themes)) {
        customThemesCache = data.themes;
        saveLocalBackupThemes(customThemesCache);
        return true;
      }
    }
  } catch (err) {
    console.error("Save theme error:", err);
  }
  // Local fallback
  const idx = customThemesCache.findIndex(t => t.name === themeObj.name);
  if (idx >= 0) customThemesCache[idx] = themeObj;
  else customThemesCache.push(themeObj);
  saveLocalBackupThemes(customThemesCache);
  return true;
}

async function postThemeDelete(name) {
  try {
    const res = await fetch("/api/themes/delete", {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify({ name }),
    });
    if (res.ok) {
      const data = await res.json();
      if (Array.isArray(data.themes)) {
        customThemesCache = data.themes;
        saveLocalBackupThemes(customThemesCache);
        return true;
      }
    }
  } catch (err) {
    console.error("Delete theme error:", err);
  }
  customThemesCache = customThemesCache.filter(t => t.name !== name);
  saveLocalBackupThemes(customThemesCache);
  return true;
}

function renderCustomThemes() {
  const container = document.querySelector("#customThemePills");
  if (!container) return;
  const themes = customThemesCache;
  if (themes.length === 0) {
    container.innerHTML = `<span class="empty-custom-themes">No custom themes saved yet. Customize colors below and click save.</span>`;
    return;
  }
  container.innerHTML = "";
  themes.forEach((th) => {
    const btn = document.createElement("button");
    btn.type = "button";
    btn.className = "preset-pill custom-preset-pill";
    btn.dataset.accent = th.accent;
    btn.dataset.text = th.text;
    btn.dataset.dim = th.dim;

    const dot = document.createElement("span");
    dot.className = "swatch-dot";
    dot.style.background = `#${th.accent}`;

    const label = document.createTextNode(` ${th.name || "Custom"} `);

    const delBtn = document.createElement("span");
    delBtn.className = "preset-pill-delete";
    delBtn.textContent = "✕";
    delBtn.title = "Delete custom theme";
    delBtn.addEventListener("click", async (e) => {
      e.stopPropagation();
      if (confirm(`Delete custom theme "${th.name}"?`)) {
        await postThemeDelete(th.name);
        renderCustomThemes();
        updateActivePresetPill(themeElements.accent.hex.value, themeElements.text.hex.value, themeElements.dim.hex.value);
        flashNotice("Custom theme deleted.");
      }
    });

    btn.append(dot, label, delBtn);
    btn.addEventListener("click", () => {
      applyThemePreset(th.accent, th.text, th.dim);
    });
    container.appendChild(btn);
  });
  updateActivePresetPill(themeElements.accent.hex.value, themeElements.text.hex.value, themeElements.dim.hex.value);
}

const saveCustomThemeBtn = document.querySelector("#saveCustomThemeBtn");
if (saveCustomThemeBtn) {
  saveCustomThemeBtn.addEventListener("click", async () => {
    const accent = normalizeHex(themeElements.accent.hex.value);
    const text = normalizeHex(themeElements.text.hex.value);
    const dim = normalizeHex(themeElements.dim.hex.value);
    if (!accent || !text || !dim) {
      flashNotice("Please provide valid 6-digit hex values for all colors before saving.", "error");
      return;
    }
    const name = prompt("Enter a name for your custom theme:", `Theme #${accent.slice(0, 4)}`);
    if (!name || !name.trim()) return;
    const themeObj = { name: name.trim(), accent, text, dim };
    await postThemeSave(themeObj);
    renderCustomThemes();
    updateActivePresetPill(accent, text, dim);
    flashNotice(`Saved custom theme "${name.trim()}".`);
  });
}

// Initial fetch
fetchCustomThemes();

if (elements.refresh) elements.refresh.addEventListener("click", () => loadSettings({ announce: true }));

updateBrightness(elements.brightness.value);
for (const role of themeRoles) updateTheme(role, themeElements[role].hex.value);
renderCustomThemes();
updateActivePresetPill(themeElements.accent.hex.value, themeElements.text.hex.value, themeElements.dim.hex.value);
let initialTab = "library";
if (location.pathname.endsWith("/settings.html") || location.pathname.endsWith("/settings")) {
  initialTab = "settings";
} else if (location.pathname.endsWith("/upload.html") || location.pathname.endsWith("/upload")) {
  initialTab = "upload";
}
activateTab(initialTab, { updatePath: false });
updateClockDisplays();
setInterval(updateClockDisplays, 1000);
loadSettings({ initial: true });
autoSyncTimeWithDevice();

setInterval(() => {
  loadSettings();
}, POLL_INTERVAL_MS);

async function updateNetwork(remove, forgetAll = false) {
  const ssid = document.getElementById("networkName").value;
  const input = document.getElementById("networkPass");
  const message = document.getElementById("networkResult");
  if (!forgetAll && !ssid) { message.textContent = "Enter a network name."; return; }
  if (forgetAll) {
    if (!confirm("Remove every saved Wi-Fi network from Framini?")) return;
  } else if (remove && !confirm("Forget this saved network?")) return;
  try {
    const res = await fetch("/api/network", {
      method: "POST", headers: {"Content-Type":"application/json"},
      body: JSON.stringify(forgetAll ? {forgetAll: true} : {ssid, password: remove ? "" : input.value, remove})
    });
    if (res.ok) document.getElementById("networkName").value = "";
    message.textContent = res.ok ? (forgetAll ? "All networks forgotten." : remove ? "Network forgotten." : "Saved. Close Web Manager on Framini, then reopen it.") :
      "Check the network name, password and five-network limit.";
  } catch { message.textContent = "Connect to the Framini hotspot and try again."; }
  finally { input.value = ""; }
}
document.getElementById("forgetAllNetworks").onclick = () => updateNetwork(true, true);
document.getElementById("saveNetwork").onclick = () => updateNetwork(false);
document.getElementById("removeNetwork").onclick = () => updateNetwork(true);
