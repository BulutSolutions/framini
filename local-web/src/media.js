export const MAX_DURATION_SECONDS = 20 * 60;
export const MAX_JPEG_FRAME_BYTES = 256 * 1024;
// q4 can overflow the WASM MJPEG encoder's output buffer and silently wedge the worker.
export const QUANTIZER_LADDER = Object.freeze([7, 11, 16, 22, 28]);
export const VIDEO_FILTER = "scale=480:480:force_original_aspect_ratio=increase,crop=480:480,fps=8";

/**
 * Scan bytes exactly as the firmware's simple MJPEG reader does: an SOI
 * marker begins a frame and the next EOI marker ends it. AVI bytes outside
 * those markers are ignored.
 */
export function scanJpegFrames(bytes) {
  const sizes = [];
  let frameStart = -1;

  for (let i = 1; i < bytes.length; i += 1) {
    if (frameStart < 0 && bytes[i - 1] === 0xff && bytes[i] === 0xd8) {
      frameStart = i - 1;
      continue;
    }
    if (frameStart >= 0 && bytes[i - 1] === 0xff && bytes[i] === 0xd9) {
      sizes.push(i - frameStart + 1);
      frameStart = -1;
    }
  }

  return {
    frameCount: sizes.length,
    largestFrame: sizes.length ? Math.max(...sizes) : 0,
    averageFrameSize: sizes.length
      ? sizes.reduce((total, size) => total + size, 0) / sizes.length
      : 0,
    oversizedFrames: sizes.filter((size) => size > MAX_JPEG_FRAME_BYTES).length,
    hasUnterminatedFrame: frameStart >= 0,
  };
}

export function safeBaseName(filename) {
  const withoutExtension = filename.trim().replace(/\.[^.]+$/, "");
  return withoutExtension
    .normalize("NFKC")
    .replace(/[^A-Za-z0-9_-]+/g, "-")
    .replace(/-+/g, "-")
    .replace(/^[-_]+|[-_]+$/g, "")
    .slice(0, 96);
}

/** SHA-256 fallback for browsers that hide Web Crypto on plain HTTP origins. */
export function sha256Fallback(input) {
  const constants = new Uint32Array(64);
  const hash = new Uint32Array(8);
  const primes = [];
  for (let candidate = 2; primes.length < 64; candidate += 1) {
    if (primes.every((prime) => candidate % prime)) primes.push(candidate);
  }
  primes.forEach((prime, index) => {
    if (index < 8) hash[index] = (Math.sqrt(prime) * 0x100000000) >>> 0;
    constants[index] = (Math.cbrt(prime) * 0x100000000) >>> 0;
  });
  const bitLength = input.length * 8;
  const paddedLength = Math.ceil((input.length + 9) / 64) * 64;
  const padded = new Uint8Array(paddedLength);
  padded.set(input);
  padded[input.length] = 0x80;
  const view = new DataView(padded.buffer);
  view.setUint32(paddedLength - 8, Math.floor(bitLength / 0x100000000));
  view.setUint32(paddedLength - 4, bitLength >>> 0);
  const words = new Uint32Array(64);
  const rotate = (value, count) => (value >>> count) | (value << (32 - count));
  for (let offset = 0; offset < paddedLength; offset += 64) {
    for (let i = 0; i < 16; i += 1) words[i] = view.getUint32(offset + i * 4);
    for (let i = 16; i < 64; i += 1) {
      const s0 = rotate(words[i - 15], 7) ^ rotate(words[i - 15], 18) ^ (words[i - 15] >>> 3);
      const s1 = rotate(words[i - 2], 17) ^ rotate(words[i - 2], 19) ^ (words[i - 2] >>> 10);
      words[i] = (words[i - 16] + s0 + words[i - 7] + s1) >>> 0;
    }
    let [a, b, c, d, e, f, g, h] = hash;
    for (let i = 0; i < 64; i += 1) {
      const s1 = rotate(e, 6) ^ rotate(e, 11) ^ rotate(e, 25);
      const choice = (e & f) ^ (~e & g);
      const temp1 = (h + s1 + choice + constants[i] + words[i]) >>> 0;
      const s0 = rotate(a, 2) ^ rotate(a, 13) ^ rotate(a, 22);
      const majority = (a & b) ^ (a & c) ^ (b & c);
      const temp2 = (s0 + majority) >>> 0;
      h = g; g = f; f = e; e = (d + temp1) >>> 0;
      d = c; c = b; b = a; a = (temp1 + temp2) >>> 0;
    }
    [a, b, c, d, e, f, g, h].forEach((value, index) => { hash[index] = (hash[index] + value) >>> 0; });
  }
  const result = new Uint8Array(32);
  const resultView = new DataView(result.buffer);
  hash.forEach((value, index) => resultView.setUint32(index * 4, value));
  return result;
}

export function formatBytes(value) {
  if (!Number.isFinite(value) || value < 0) return "—";
  if (value < 1024) return `${value} B`;
  if (value < 1024 ** 2) return `${(value / 1024).toFixed(1)} KB`;
  if (value < 1024 ** 3) return `${(value / 1024 ** 2).toFixed(1)} MB`;
  return `${(value / 1024 ** 3).toFixed(1)} GB`;
}
