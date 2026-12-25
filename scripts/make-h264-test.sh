#!/usr/bin/env bash
# Usage: make-h264-test.sh <clip.mp4> <out.h264> <out.index>
# The clip's video as a raw stream, and an index. Line n of the index holds the
# timestamp of the n-th compressed picture (decoding order) and FFmpeg's checksum
# of the n-th displayed picture (NV12, visible area). H.264 decoding is exact, so
# a correct decoder produces the same checksums.
set -euo pipefail
ffmpeg -hide_banner -loglevel error -y -i "$1" -an -c:v copy \
  -bsf:v h264_mp4toannexb,h264_metadata=aud=insert -f h264 "$2"
paste -d' ' \
  <(ffprobe -v error -select_streams v:0 -show_entries packet=pts -of csv=p=0 "$1" | tr -d ',') \
  <(ffmpeg -hide_banner -loglevel error -y -i "$1" -an -fps_mode passthrough -pix_fmt nv12 \
      -f framecrc - | awk -F', *' '!/^#/ {print $6}') > "$3"
