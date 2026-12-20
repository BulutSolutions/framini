import assert from "node:assert/strict";
import test from "node:test";

import { muxMjpegAvi } from "../src/avi-muxer.js";
import {
  DEFAULT_JPEG_QUALITY,
  PLAYBACK_JPEG_FRAME_BUDGET_BYTES,
  encodeFrame,
  frameCountForDuration,
  sampledPixelsAreSentinel,
} from "../src/canvas-transcoder.js";
import { MAX_JPEG_FRAME_BYTES, scanJpegFrames } from "../src/media.js";

const decoder = new TextDecoder("latin1");

function jpeg(payloadLength) {
  return Uint8Array.from([
    0xff, 0xd8,
    ...Array.from({ length: payloadLength }, (_, index) => (index % 250) + 1),
    0xff, 0xd9,
  ]);
}

function findFourCC(bytes, value, from = 0) {
  const encoded = new TextEncoder().encode(value);
  outer: for (let offset = from; offset <= bytes.length - 4; offset += 1) {
    for (let index = 0; index < 4; index += 1) {
      if (bytes[offset + index] !== encoded[index]) continue outer;
    }
    return offset;
  }
  return -1;
}

function parseAvi(bytes) {
  const view = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);
  const movi = findFourCC(bytes, "movi");
  const idx1 = findFourCC(bytes, "idx1", movi + 4);
  assert.notEqual(movi, -1);
  assert.notEqual(idx1, -1);
  const indexLength = view.getUint32(idx1 + 4, true);
  const entries = [];
  for (let offset = idx1 + 8; offset < idx1 + 8 + indexLength; offset += 16) {
    entries.push({
      id: decoder.decode(bytes.subarray(offset, offset + 4)),
      flags: view.getUint32(offset + 4, true),
      relativeOffset: view.getUint32(offset + 8, true),
      size: view.getUint32(offset + 12, true),
    });
  }
  return { view, movi, idx1, entries };
}

test("uses ceil(duration × 8) for exact extraction frame counts", () => {
  assert.equal(frameCountForDuration(0.001), 1);
  assert.equal(frameCountForDuration(0.125), 1);
  assert.equal(frameCountForDuration(0.126), 2);
  assert.equal(frameCountForDuration(25), 200);
});

test("caps a 25-second canvas AVI at the 32 KiB/frame playback budget", () => {
  const frameCount = frameCountForDuration(25);
  const frames = Array.from(
    { length: frameCount },
    () => jpeg(PLAYBACK_JPEG_FRAME_BUDGET_BYTES - 4)
  );
  const bytes = muxMjpegAvi(frames);

  assert.equal(DEFAULT_JPEG_QUALITY, 0.60);
  assert.equal(frameCount, 200);
  assert.equal(bytes.length, 6_558_632);
});

function noisyCanvas(encodedSizeAtQuality) {
  // Keep a real, deliberately high-entropy 480x480 RGBA frame behind the
  // canvas stub so the regression fixture represents detailed camera content.
  const pixels = new Uint8ClampedArray(480 * 480 * 4);
  let state = 0x9e3779b9;
  for (let offset = 0; offset < pixels.length; offset += 4) {
    state ^= state << 13;
    state ^= state >>> 17;
    state ^= state << 5;
    pixels[offset] = state & 0xff;
    pixels[offset + 1] = (state >>> 8) & 0xff;
    pixels[offset + 2] = (state >>> 16) & 0xff;
    pixels[offset + 3] = 0xff;
  }
  return {
    width: 480,
    height: 480,
    pixels,
    toBlob(callback, type, quality) {
      assert.equal(type, "image/jpeg");
      callback(new Blob([new Uint8Array(encodedSizeAtQuality(quality))], { type }));
    },
  };
}

test("accepts noisy frames that exceed only the playback target at minimum quality", async () => {
  const frames = [];
  for (let index = 0; index < 4; index += 1) {
    const canvas = noisyCanvas((quality) => (
      quality <= 0.25
        ? PLAYBACK_JPEG_FRAME_BUDGET_BYTES + 4096 + index * 512
        : PLAYBACK_JPEG_FRAME_BUDGET_BYTES + 8192
    ));
    frames.push(await encodeFrame(canvas, DEFAULT_JPEG_QUALITY));
  }

  const overBudgetFrames = frames.filter((frame) => frame.exceedsPlaybackBudget).length;
  const averageFrameBytes = frames.reduce((total, frame) => total + frame.bytes.length, 0) / frames.length;
  assert.equal(overBudgetFrames, 4);
  assert.equal(averageFrameBytes, 37_632);
  assert.ok(frames.every((frame) => frame.quality === 0.25));
});

test("still rejects a minimum-quality JPEG above the firmware buffer cap", async () => {
  const canvas = noisyCanvas(() => MAX_JPEG_FRAME_BYTES + 1);
  await assert.rejects(
    encodeFrame(canvas, DEFAULT_JPEG_QUALITY),
    (error) => {
      assert.match(error.message, /exceeding the 256 KiB firmware buffer safety cap/);
      return true;
    }
  );
});

test("does not treat a solid-black decoded frame as an unpainted sentinel", () => {
  const blackPixels = Array.from({ length: 9 }, () => Uint8ClampedArray.of(0, 0, 0, 255));
  const sentinelPixels = Array.from({ length: 9 }, () => Uint8ClampedArray.of(255, 0, 255, 255));

  assert.equal(sampledPixelsAreSentinel(blackPixels), false);
  assert.equal(sampledPixelsAreSentinel(sentinelPixels), true);
});

test("writes the exact number of video frames and balanced JPEG markers", () => {
  const frames = [jpeg(4), jpeg(7), jpeg(10)];
  const bytes = muxMjpegAvi(frames);
  const parsed = parseAvi(bytes);
  const validation = scanJpegFrames(bytes);
  assert.equal(parsed.entries.length, frames.length);
  assert.equal(parsed.view.getUint32(findFourCC(bytes, "avih") + 8 + 16, true), frames.length);
  assert.deepEqual(validation, {
    frameCount: frames.length,
    largestFrame: frames.at(-1).length,
    averageFrameSize: 11,
    oversizedFrames: 0,
    hasUnterminatedFrame: false,
  });
});

test("pads odd-sized 00dc chunks without including padding in chunk sizes", () => {
  const frames = [jpeg(1), jpeg(2)]; // 5 bytes (odd), then 6 bytes (even)
  const bytes = muxMjpegAvi(frames);
  const { view, movi, entries } = parseAvi(bytes);
  const firstChunk = movi + entries[0].relativeOffset;
  const secondChunk = movi + entries[1].relativeOffset;
  assert.equal(entries[0].size, 5);
  assert.equal(view.getUint32(firstChunk + 4, true), 5);
  assert.equal(bytes[firstChunk + 8 + 5], 0);
  assert.equal(secondChunk, firstChunk + 8 + 5 + 1);
  assert.equal(entries[1].size, 6);
});

test("idx1 offsets resolve to each indexed 00dc chunk and payload", () => {
  const frames = [jpeg(3), jpeg(8), jpeg(5)];
  const bytes = muxMjpegAvi(frames);
  const { view, movi, entries } = parseAvi(bytes);
  entries.forEach((entry, index) => {
    const chunk = movi + entry.relativeOffset;
    assert.equal(decoder.decode(bytes.subarray(chunk, chunk + 4)), "00dc");
    assert.equal(view.getUint32(chunk + 4, true), frames[index].length);
    assert.deepEqual(bytes.subarray(chunk + 8, chunk + 8 + entry.size), frames[index]);
    assert.equal(entry.flags, 0x10);
  });
});

test("patches RIFF, LIST, movi, and idx1 length fields to the final size", () => {
  const frames = [jpeg(1), jpeg(11), jpeg(2), jpeg(13)];
  const bytes = muxMjpegAvi(frames);
  const { view, movi, idx1, entries } = parseAvi(bytes);
  const hdrl = findFourCC(bytes, "hdrl");
  assert.equal(decoder.decode(bytes.subarray(0, 4)), "RIFF");
  assert.equal(view.getUint32(4, true), bytes.length - 8);
  assert.equal(view.getUint32(hdrl - 4, true), (movi - 8) - hdrl);
  assert.equal(view.getUint32(movi - 4, true), idx1 - movi);
  assert.equal(view.getUint32(idx1 + 4, true), entries.length * 16);
  assert.equal(idx1 + 8 + entries.length * 16, bytes.length);

  const expectedSize = 232
    + frames.reduce((total, frame) => total + 8 + frame.length + (frame.length & 1), 0)
    + frames.length * 16;
  assert.equal(bytes.length, expectedSize);
});
