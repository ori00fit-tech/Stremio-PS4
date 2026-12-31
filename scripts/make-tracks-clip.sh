#!/usr/bin/env bash
# Usage: make-tracks-clip.sh <out.mkv> <out.srt> [size] [out with a font of 8 MB]
# 20 s of 30 fps HEVC Main 10 with two sound tracks (high beeps, "eng"; low beeps,
# "fra"), a flash with every beep, and two subtitle tracks. Every two seconds a
# subtitle shows its own number for 1.5 s. The separate file is a third set. Three
# chapters, the second one is an opening of 12 s.
set -euo pipefail
TMP="$(mktemp -d)"
trap 'rm -r "$TMP"' EXIT
subtitles() {
  for i in $(seq 0 9); do
    printf '%d\n00:00:%02d,000 --> 00:00:%02d,500\n%s\n\n' $((i + 1)) $((i * 2)) $((i * 2 + 1)) "${1//#/$i}"
  done
}
subtitles '<i>English subtitle</i> number #' > "$TMP/eng.srt"
subtitles $'Sous-titre français numéro #\nDeuxième ligne : é à ç œ' > "$TMP/fra.srt"
subtitles 'Subtitle # from a separate file' > "$2"
{
  echo ';FFMETADATA1'
  for c in '0 4000 Before' '4000 16000 Opening' '16000 20000 After'; do
    read -r from to name <<< "$c"
    printf '[CHAPTER]\nTIMEBASE=1/1000\nSTART=%s\nEND=%s\ntitle=%s\n' "$from" "$to" "$name"
  done
} > "$TMP/chapters.txt"
beep() { echo "aevalsrc='0.3*sin(2*PI*$1*t)*lt(mod(t,1),0.1)|0.3*sin(2*PI*$1*t)*lt(mod(t,1),0.1)':s=48000:d=20"; }
ffmpeg -hide_banner -loglevel error -y \
  -f lavfi -i "testsrc2=size=${3:-1920x1080}:rate=30:duration=20" -f lavfi -i "$(beep 880)" -f lavfi -i "$(beep 330)" \
  -i "$TMP/eng.srt" -i "$TMP/fra.srt" -f ffmetadata -i "$TMP/chapters.txt" -map_chapters 5 -map 0:v -map 1:a -map 2:a -map 3:s -map 4:s \
  -vf "drawbox=x=iw*0.78:y=ih*0.64:w=iw*0.17:h=ih*0.3:color=black:t=fill,drawbox=x=iw*0.78:y=ih*0.64:w=iw*0.17:h=ih*0.3:color=white:t=fill:enable='lt(mod(t,1),0.1)',format=yuv420p10le" \
  -c:v libx265 -preset superfast -b:v 2500k \
  -x265-params "log-level=error:level-idc=4:vbv-maxrate=5000:vbv-bufsize=5000:keyint=60:min-keyint=60:scenecut=0:open-gop=0" \
  -colorspace bt709 -color_primaries bt709 -color_trc bt709 -color_range tv \
  -c:a aac -b:a 96k -c:s srt \
  -metadata:s:a:0 language=eng -metadata:s:a:0 title="High beeps" -metadata:s:a:1 language=fra -metadata:s:a:1 title="Low beeps" \
  -metadata:s:s:0 language=eng -metadata:s:s:1 language=fra "$1"
if [ -n "${4:-}" ]; then
  head -c 8388608 /dev/zero > "$TMP/font.ttf"
  ffmpeg -hide_banner -loglevel error -y -i "$1" -map 0 -c copy -attach "$TMP/font.ttf" -metadata:s:t mimetype=font/ttf "$4"
fi
