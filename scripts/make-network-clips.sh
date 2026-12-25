#!/usr/bin/env bash
# Generates the clips in testdata/ that the app plays from the network: the same
# 20 s, 1280x720, 30 fps H.264 + AAC as MP4 and as HLS. Entirely synthetic: a
# flash and a beep start together every second. Run it only to change them; the
# app refers to them by commit.
set -euo pipefail
OUT="${1:-testdata}"
mkdir -p "$OUT/hls"
ffmpeg -hide_banner -loglevel error -y \
  -f lavfi -i "testsrc2=size=1280x720:rate=30:duration=20" \
  -f lavfi -i "aevalsrc='0.3*sin(2*PI*880*t)*lt(mod(t,1),0.1)|0.3*sin(2*PI*880*t)*lt(mod(t,1),0.1)':s=48000:d=20" \
  -vf "drawbox=x=1000:y=460:w=220:h=220:color=black:t=fill,drawbox=x=1000:y=460:w=220:h=220:color=white:t=fill:enable='lt(mod(t,1),0.1)',format=yuv420p" \
  -c:v libx264 -profile:v high -level 4.0 -preset slow -b:v 1200k -maxrate 2M -bufsize 2M \
  -g 60 -keyint_min 60 -sc_threshold 0 \
  -colorspace bt709 -color_primaries bt709 -color_trc bt709 -color_range tv \
  -c:a aac -b:a 96k -movflags +faststart "$OUT/clip.mp4"
ffmpeg -hide_banner -loglevel error -y -i "$OUT/clip.mp4" -c copy \
  -f hls -hls_time 4 -hls_playlist_type vod \
  -hls_segment_filename "$OUT/hls/clip%d.ts" "$OUT/hls/clip.m3u8"
# The same pictures as MKV with E-AC-3 5.1 sound: needs our own engine, a software
# sound decoder and a downmix to stereo.
ffmpeg -hide_banner -loglevel error -y -i "$OUT/clip.mp4" -c:v copy \
  -af "pan=5.1|FL=c0|FR=c1|FC=0.3*c0|LFE=0*c0|BL=0.3*c0|BR=0.3*c1" -c:a eac3 -b:a 192k "$OUT/clip.mkv"
# 1080p HEVC at a bit rate one connection to the console did not reach (3.3 Mbit/s).
ffmpeg -hide_banner -loglevel error -y \
  -f lavfi -i "testsrc2=size=1920x1080:rate=30:duration=20" -i "$OUT/clip.mp4" -map 0:v -map 1:a \
  -vf "drawbox=x=1500:y=690:w=330:h=330:color=black:t=fill,drawbox=x=1500:y=690:w=330:h=330:color=white:t=fill:enable='lt(mod(t,1),0.1)',format=yuv420p" \
  -c:v libx265 -preset fast -b:v 5M \
  -x265-params "log-level=error:level-idc=4:vbv-maxrate=8000:vbv-bufsize=8000:keyint=60:min-keyint=60:scenecut=0:open-gop=0" \
  -colorspace bt709 -color_primaries bt709 -color_trc bt709 -color_range tv \
  -c:a copy "$OUT/hevc.mkv"
