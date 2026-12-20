export const AVI_WIDTH = 480;
export const AVI_HEIGHT = 480;
// Must equal the firmware player's fixed rate: apps/framini/include/config.h VIDEO_TARGET_FPS.
export const AVI_FPS = 8;

const AVIF_HASINDEX = 0x10;
const AVIIF_KEYFRAME = 0x10;

function asBytes(frame) {
  if (frame instanceof Uint8Array) return frame;
  if (frame instanceof ArrayBuffer) return new Uint8Array(frame);
  if (ArrayBuffer.isView(frame)) {
    return new Uint8Array(frame.buffer, frame.byteOffset, frame.byteLength);
  }
  throw new TypeError("AVI frames must be Uint8Array, ArrayBuffer, or an ArrayBuffer view.");
}

function fourCC(view, offset, value) {
  for (let index = 0; index < 4; index += 1) {
    view.setUint8(offset + index, value.charCodeAt(index));
  }
}

function createWriter(bytes) {
  const view = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);
  let offset = 0;
  return {
    get offset() { return offset; },
    fourCC(value) { fourCC(view, offset, value); offset += 4; },
    u16(value) { view.setUint16(offset, value, true); offset += 2; },
    i16(value) { view.setInt16(offset, value, true); offset += 2; },
    u32(value) { view.setUint32(offset, value >>> 0, true); offset += 4; },
    bytes(value) { bytes.set(value, offset); offset += value.byteLength; },
    skip(length) { offset += length; },
    patchU32(at, value) { view.setUint32(at, value >>> 0, true); },
  };
}

/**
 * Assemble video-only MJPEG frames into a minimal AVI 1.0
 * file. This module intentionally has no DOM dependencies so the byte layout
 * can be exercised in plain Node.
 */
export function muxMjpegAvi(inputFrames, fps = AVI_FPS) {
  const frames = Array.from(inputFrames, asBytes);
  if (!frames.length) throw new Error("Cannot create an AVI without JPEG frames.");

  const effectiveFps = Number.isFinite(fps) && fps > 0 ? fps : AVI_FPS;
  const largestFrame = Math.max(...frames.map((frame) => frame.byteLength));
  const moviPayloadSize = frames.reduce(
    (total, frame) => total + 8 + frame.byteLength + (frame.byteLength & 1),
    0
  );
  const hdrlSize = 200;
  const moviListSize = 12 + moviPayloadSize;
  const indexSize = 8 + frames.length * 16;
  const totalSize = 12 + hdrlSize + moviListSize + indexSize;
  const output = new Uint8Array(totalSize);
  const writer = createWriter(output);

  writer.fourCC("RIFF");
  const riffSizeOffset = writer.offset;
  writer.u32(0);
  writer.fourCC("AVI ");

  writer.fourCC("LIST");
  const hdrlLengthOffset = writer.offset;
  writer.u32(0);
  const hdrlStart = writer.offset;
  writer.fourCC("hdrl");

  writer.fourCC("avih");
  writer.u32(56);
  writer.u32(Math.round(1_000_000 / effectiveFps));
  writer.u32(largestFrame * effectiveFps);
  writer.u32(0);
  writer.u32(AVIF_HASINDEX);
  writer.u32(frames.length);
  writer.u32(0);
  writer.u32(1);
  writer.u32(largestFrame);
  writer.u32(AVI_WIDTH);
  writer.u32(AVI_HEIGHT);
  writer.skip(16);

  writer.fourCC("LIST");
  const strlLengthOffset = writer.offset;
  writer.u32(0);
  const strlStart = writer.offset;
  writer.fourCC("strl");

  writer.fourCC("strh");
  writer.u32(56);
  writer.fourCC("vids");
  writer.fourCC("MJPG");
  writer.u32(0);
  writer.u16(0);
  writer.u16(0);
  writer.u32(0);
  writer.u32(1);
  writer.u32(effectiveFps);
  writer.u32(0);
  writer.u32(frames.length);
  writer.u32(largestFrame);
  writer.u32(0xffffffff);
  writer.u32(0);
  writer.i16(0);
  writer.i16(0);
  writer.i16(AVI_WIDTH);
  writer.i16(AVI_HEIGHT);

  writer.fourCC("strf");
  writer.u32(40);
  writer.u32(40);
  writer.u32(AVI_WIDTH);
  writer.u32(AVI_HEIGHT);
  writer.u16(1);
  writer.u16(24);
  writer.fourCC("MJPG");
  writer.u32(largestFrame);
  writer.u32(0);
  writer.u32(0);
  writer.u32(0);
  writer.u32(0);

  writer.patchU32(strlLengthOffset, writer.offset - strlStart);
  writer.patchU32(hdrlLengthOffset, writer.offset - hdrlStart);

  writer.fourCC("LIST");
  const moviLengthOffset = writer.offset;
  writer.u32(0);
  const moviFourCCOffset = writer.offset;
  writer.fourCC("movi");
  const indexEntries = [];
  for (const frame of frames) {
    const chunkOffset = writer.offset - moviFourCCOffset;
    writer.fourCC("00dc");
    writer.u32(frame.byteLength);
    writer.bytes(frame);
    if (frame.byteLength & 1) writer.skip(1);
    indexEntries.push({ chunkOffset, size: frame.byteLength });
  }
  writer.patchU32(moviLengthOffset, writer.offset - moviFourCCOffset);

  writer.fourCC("idx1");
  writer.u32(indexEntries.length * 16);
  for (const entry of indexEntries) {
    writer.fourCC("00dc");
    writer.u32(AVIIF_KEYFRAME);
    writer.u32(entry.chunkOffset);
    writer.u32(entry.size);
  }

  writer.patchU32(riffSizeOffset, writer.offset - 8);
  if (writer.offset !== output.byteLength) {
    throw new Error(`AVI size calculation mismatch: wrote ${writer.offset}, allocated ${output.byteLength}.`);
  }
  return output;
}
