#!/usr/bin/env bash
# Usage: make-hevc-test.sh <8|10> <out.h265> <out.index>
# 3 s of 1080p HEVC (Main or Main 10, level 4) with an index as in make-h264-test.sh.
# The checksums of 10-bit pictures are those of P010: samples in the upper bits.
set -euo pipefail
case "$1" in
  8) FORMAT=yuv420p RAW=nv12 RATE=6M ;;
  10) FORMAT=yuv420p10le RAW=p010le RATE=4M ;;
  *) exit 1 ;;
esac
shift
TMP="$(mktemp -d)"
trap 'rm -r "$TMP"' EXIT
ffmpeg -hide_banner -loglevel error -y -f lavfi -i "testsrc2=size=1920x1080:rate=30:duration=3" \
  -pix_fmt "$FORMAT" -c:v libx265 -preset fast -b:v "$RATE" \
  -x265-params "log-level=error:level-idc=4:aud=1:repeat-headers=1:keyint=30" "$TMP/clip.mp4"
ffmpeg -hide_banner -loglevel error -y -i "$TMP/clip.mp4" -c:v copy -bsf:v hevc_mp4toannexb -f hevc "$1"
paste -d' ' \
  <(ffprobe -v error -select_streams v:0 -show_entries packet=pts -of csv=p=0 "$TMP/clip.mp4" | tr -d ',') \
  <(ffmpeg -hide_banner -loglevel error -y -i "$TMP/clip.mp4" -fps_mode passthrough -pix_fmt "$RAW" \
      -f framecrc - | awk -F', *' '!/^#/ {print $6}') > "$2"
