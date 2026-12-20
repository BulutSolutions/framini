#!/usr/bin/env bash
#
# Convert any video into the format this player can actually decode, then
# verify the result rather than assuming ffmpeg did what was asked.
#
# The device cannot transcode: the ESP32-S3 has no video encoder, and decoding
# MJPEG at 8 fps already uses about 65% of the frame budget. So conversion
# happens here, once, before the file reaches the SD card.
#
# Target format, all of which are hard requirements:
#   container  AVI          (file_catalog only lists .avi)
#   codec      MJPEG        (the only decoder on the device)
#   size       exactly 480x480, aspect preserved, padded with black
#   rate       8 fps        (VIDEO_TARGET_FPS)
#   audio      none         (nothing plays it)
#   frames     under 256 KB compressed each (MJPEG_MAX_FRAME_SIZE)
#
# Padding is black, and the panel is a true-black AMOLED, so padded pixels are
# simply unlit. A 16:9 clip looks letterboxed with no visible bars.
#
# Usage:
#   tools/prepare-video.sh input.mp4 [more...]      -> ./converted/
#   tools/prepare-video.sh -o /Volumes/SD/videos in.mp4
#   tools/prepare-video.sh -o /Volumes/SD/videos ~/clips/*.mp4

set -uo pipefail

W=480; H=480; FPS=8
MAX_FRAME=$((256 * 1024))
QUALITY_LADDER=(6 9 12 16 20)      # ffmpeg -q:v; higher = smaller frames
OUT_DIR="./converted"

usage() { sed -n '3,26p' "$0" | sed 's/^# \{0,1\}//'; exit "${1:-0}"; }

while getopts ":o:h" opt; do
  case $opt in
    o) OUT_DIR="$OPTARG" ;;
    h) usage 0 ;;
    *) echo "unknown option -$OPTARG" >&2; usage 1 ;;
  esac
done
shift $((OPTIND - 1))
[ $# -eq 0 ] && usage 1

command -v ffmpeg  >/dev/null || { echo "ffmpeg not found (brew install ffmpeg)" >&2; exit 1; }
command -v ffprobe >/dev/null || { echo "ffprobe not found" >&2; exit 1; }
mkdir -p "$OUT_DIR" || exit 1

# Scale to fit inside 480x480 without distorting, then pad to exactly 480x480.
# force_original_aspect_ratio=decrease is what preserves the original shape.
VF="scale=${W}:${H}:force_original_aspect_ratio=decrease,pad=${W}:${H}:(ow-iw)/2:(oh-ih)/2:color=black"

# Largest single compressed frame in an AVI, via packet sizes.
largest_frame() {
    ffprobe -v error -select_streams v:0 -show_entries packet=size \
            -of csv=p=0 "$1" 2>/dev/null | sort -rn | head -1
}

sanitize() {
    # macOS creates ._ sidecars and the catalog rejects leading dots; also
    # avoid spaces, which make the on-device filename column harder to read.
    basename "$1" | sed 's/\.[^.]*$//' | tr ' ' '_' | tr -cd 'A-Za-z0-9._-' \
        | sed 's/^[._]*//'
}

ok=0; failed=0
for input in "$@"; do
    [ -f "$input" ] || { echo "skip (not a file): $input" >&2; failed=$((failed+1)); continue; }
    name=$(sanitize "$input")
    [ -z "$name" ] && name="video"
    output="$OUT_DIR/$name.avi"

    src=$(ffprobe -v error -select_streams v:0 -show_entries stream=width,height \
                  -of csv=p=0:s=x "$1" 2>/dev/null)
    printf '%s  (%s)\n' "$(basename "$input")" "${src:-unknown source size}"

    converted=0
    for q in "${QUALITY_LADDER[@]}"; do
        if ! ffmpeg -y -v error -i "$input" \
                    -vf "$VF" -c:v mjpeg -q:v "$q" -r "$FPS" -an \
                    -f avi "$output" </dev/null; then
            echo "   ffmpeg failed" >&2
            break
        fi
        big=$(largest_frame "$output")
        if [ -n "$big" ] && [ "$big" -le "$MAX_FRAME" ]; then
            # Verify the geometry rather than trusting the filter chain.
            dims=$(ffprobe -v error -select_streams v:0 \
                           -show_entries stream=width,height -of csv=p=0:s=x "$output")
            if [ "$dims" != "${W}x${H}" ]; then
                echo "   REJECTED: produced $dims, expected ${W}x${H}" >&2
                break
            fi
            printf '   -> %s  q=%s  largest frame %s KB  %s\n' \
                   "$output" "$q" "$((big / 1024))" "$dims"
            converted=1
            break
        fi
        printf '   q=%s gave a %s KB frame (cap %s KB), retrying lower quality\n' \
               "$q" "$(( ${big:-0} / 1024 ))" "$((MAX_FRAME / 1024))"
    done

    if [ "$converted" -eq 1 ]; then ok=$((ok+1)); else
        rm -f "$output"; failed=$((failed+1))
        echo "   FAILED: could not get every frame under $((MAX_FRAME / 1024)) KB" >&2
    fi
done

echo
echo "converted $ok, failed $failed  ->  $OUT_DIR"
[ "$failed" -gt 0 ] && exit 1
exit 0
