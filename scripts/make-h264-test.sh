#!/usr/bin/env bash
# Usage: make-h264-test.sh <clip.mp4> <out.h264> <out.sums>
# The clip's video as a raw stream, and FFmpeg's checksum of every decoded frame
# (NV12, visible area, display order). H.264 decoding is exact, so a correct
# decoder produces the same checksums.
set -euo pipefail
ffmpeg -hide_banner -loglevel error -y -i "$1" -an -c:v copy \
  -bsf:v h264_mp4toannexb,h264_metadata=aud=insert -f h264 "$2"
ffmpeg -hide_banner -loglevel error -y -i "$1" -an -fps_mode passthrough -pix_fmt nv12 \
  -f framecrc - | awk -F', *' '!/^#/ {print $6}' > "$3"
