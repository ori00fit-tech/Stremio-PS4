#!/usr/bin/env bash
# Usage: make-hevc-test.sh <out.h265> <out.index>
# 3 s of 1080p HEVC (Main, level 4) with an index as in make-h264-test.sh.
set -euo pipefail
TMP="$(mktemp -d)"
trap 'rm -r "$TMP"' EXIT
ffmpeg -hide_banner -loglevel error -y -f lavfi -i "testsrc2=size=1920x1080:rate=30:duration=3" \
  -pix_fmt yuv420p -c:v libx265 -preset fast -b:v 6M \
  -x265-params "log-level=error:level-idc=4:aud=1:repeat-headers=1:keyint=30" "$TMP/clip.mp4"
ffmpeg -hide_banner -loglevel error -y -i "$TMP/clip.mp4" -c:v copy -bsf:v hevc_mp4toannexb -f hevc "$1"
paste -d' ' \
  <(ffprobe -v error -select_streams v:0 -show_entries packet=pts -of csv=p=0 "$TMP/clip.mp4" | tr -d ',') \
  <(ffmpeg -hide_banner -loglevel error -y -i "$TMP/clip.mp4" -fps_mode passthrough -pix_fmt nv12 \
      -f framecrc - | awk -F', *' '!/^#/ {print $6}') > "$2"
