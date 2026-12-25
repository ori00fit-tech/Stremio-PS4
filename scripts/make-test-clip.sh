#!/usr/bin/env bash
# Generates the 20 s test clip: H.264 High 4.1 1080p30, AAC-LC 48 kHz stereo.
# A white flash and a beep start together every second to check A/V sync.
set -euo pipefail
ffmpeg -hide_banner -loglevel error -y \
  -f lavfi -i "testsrc2=size=1920x1080:rate=30:duration=20" \
  -f lavfi -i "aevalsrc='0.3*sin(2*PI*880*t)*lt(mod(t,1),0.1)|0.3*sin(2*PI*880*t)*lt(mod(t,1),0.1)':s=48000:d=20" \
  -vf "drawbox=x=1520:y=700:w=300:h=300:color=black:t=fill,drawbox=x=1520:y=700:w=300:h=300:color=white:t=fill:enable='lt(mod(t,1),0.1)',format=yuv420p" \
  -c:v libx264 -profile:v high -level 4.1 -preset veryfast -b:v 5M -maxrate 8M -bufsize 8M -g 60 \
  -colorspace bt709 -color_primaries bt709 -color_trc bt709 -color_range tv \
  -c:a aac -b:a 128k -movflags +faststart "$1"
