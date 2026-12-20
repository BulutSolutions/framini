import test from "node:test";
import assert from "node:assert/strict";
import {
  MAX_JPEG_FRAME_BYTES,
  QUANTIZER_LADDER,
  safeBaseName,
  scanJpegFrames,
  sha256Fallback,
} from "../src/media.js";

test("quantizer ladder avoids the MJPEG encoder's unsafe q4 setting", () => {
  assert.equal(QUANTIZER_LADDER[0], 7);
  assert.equal(QUANTIZER_LADDER.includes(4), false);
});

test("scanner ignores AVI bytes and measures inclusive SOI/EOI frames", () => {
  const bytes = Uint8Array.from([
    0x52, 0x49, 0x46, 0x46,
    0xff, 0xd8, 0x01, 0x02, 0xff, 0xd9,
    0x00, 0xff, 0xd8, 0x03, 0xff, 0xd9, 0x00,
  ]);
  assert.deepEqual(scanJpegFrames(bytes), {
    frameCount: 2,
    largestFrame: 6,
    averageFrameSize: 5.5,
    oversizedFrames: 0,
    hasUnterminatedFrame: false,
  });
});

test("scanner flags a frame one byte above the firmware limit", () => {
  const bytes = new Uint8Array(MAX_JPEG_FRAME_BYTES + 1);
  bytes.set([0xff, 0xd8], 0);
  bytes.set([0xff, 0xd9], bytes.length - 2);
  const result = scanJpegFrames(bytes);
  assert.equal(result.largestFrame, MAX_JPEG_FRAME_BYTES + 1);
  assert.equal(result.oversizedFrames, 1);
});

test("scanner reports unterminated frames", () => {
  assert.equal(scanJpegFrames(Uint8Array.from([0xff, 0xd8, 1, 2])).hasUnterminatedFrame, true);
});

test("device names lose extensions and unsafe path characters", () => {
  assert.equal(safeBaseName("  Holiday / Cut.MOV  "), "Holiday-Cut");
});

test("HTTP fallback SHA-256 matches a standard test vector", () => {
  const digest = [...sha256Fallback(new TextEncoder().encode("abc"))]
    .map((value) => value.toString(16).padStart(2, "0"))
    .join("");
  assert.equal(digest, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
});
