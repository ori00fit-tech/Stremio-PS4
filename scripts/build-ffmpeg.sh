#!/usr/bin/env bash
# Builds the parts of FFmpeg we use: reading containers and decoding sound. Video is
# decoded by the console. LGPL 2.1 or later: no --enable-gpl, no --enable-nonfree.
#
#   scripts/build-ffmpeg.sh ps4 <install-dir> <ps4-sdk>
#   scripts/build-ffmpeg.sh host <install-dir>       (for the tests)
set -euo pipefail

VERSION=7.1.1
SHA256=733984395e0dbbe5c046abda2dc49a5544e7e0e1e2366bba849222ae9e3a03b1
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
TARGET="$1" OUT="$(realpath -m "$2")" SDK="$(realpath -m "${3:-.}")"
PATCHES=("$ROOT"/third_party/ffmpeg/*.patch)
STAMP="$(cat "$0" "${PATCHES[@]}" | sha256sum | cut -d' ' -f1)"
if [ "$(cat "$OUT/.complete" 2>/dev/null || true)" = "$STAMP" ]; then exit 0; fi

mkdir -p "$OUT/work"
cd "$OUT/work"
if ! echo "$SHA256  ffmpeg.tar.xz" | sha256sum -c --status 2>/dev/null; then
  curl -fsSL --retry 3 -o ffmpeg.tar.xz "https://ffmpeg.org/releases/ffmpeg-$VERSION.tar.xz"
  echo "$SHA256  ffmpeg.tar.xz" | sha256sum -c --status || { echo "FFmpeg: wrong checksum" >&2; exit 1; }
fi
rm -rf source build
mkdir source build
tar xf ffmpeg.tar.xz -C source --strip-components=1
for p in "${PATCHES[@]}"; do patch -s -d source -p1 < "$p"; done
cd build

options=(
  --prefix="$OUT" --disable-everything --disable-autodetect --disable-programs --disable-doc
  --disable-network --disable-pthreads --disable-avdevice --disable-avfilter --disable-swscale
  --disable-postproc --disable-debug --enable-pic
  --enable-demuxer=mov,matroska,mpegts,hls,aac
  --enable-decoder=aac,aac_latm,ac3,eac3,dca,truehd,mlp,mp2,mp3,flac,opus,vorbis,alac,pcm_s16le,pcm_s24le
  --enable-parser=h264,hevc,aac,aac_latm,ac3,dca,mlp,mpegaudio,flac,opus,vorbis
  --enable-bsf=h264_mp4toannexb,hevc_mp4toannexb,extract_extradata
)
if [ "$TARGET" = ps4 ]; then
  # Only used by configure to see which functions exist.
  cat > ../link.sh <<LINK
#!/usr/bin/env bash
out=a.out; inputs=()
while [ \$# -gt 0 ]; do
  case "\$1" in -o) out="\$2"; shift ;; -l*|*.o|*.a) inputs+=("\$1") ;; esac
  shift
done
exec ld.lld -m elf_x86_64 -pie --script "$SDK/link.x" "\${inputs[@]}" -o "\$out" -L"$SDK/lib" -lc -lkernel "$SDK/lib/crt1.o"
LINK
  chmod +x ../link.sh
  options+=(
    --enable-cross-compile --target-os=none --arch=x86_64 --cc=clang --cxx=clang++ --ld="$OUT/work/link.sh"
    --ar=llvm-ar --ranlib=llvm-ranlib --nm=llvm-nm --strip=llvm-strip --x86asmexe=nasm
    --extra-cflags="--target=x86_64-pc-freebsd12-elf -march=btver2 -funwind-tables -D_GNU_SOURCE -Dstrftime=safe_strftime -isysroot $SDK -isystem $SDK/include"
  )
fi
../source/configure "${options[@]}" > configure.log 2>&1 || { tail -n 20 ffbuild/config.log >&2; exit 1; }
grep -q '^License: LGPL version 2.1 or later' configure.log || { echo "FFmpeg: unexpected licence" >&2; exit 1; }
if [ "$TARGET" = ps4 ]; then
  # sysctl has no header; strerror_r (like strftime above) reads musl's per-thread
  # data, which the console's threads do not have.
  sed -i -E 's/define HAVE_(SYSCTL|STRERROR_R) 1/define HAVE_\1 0/' config.h
fi
make -j"$(nproc)" > make.log 2>&1 || { grep -E 'error|Error' make.log >&2; exit 1; }
make install > /dev/null
cp ../source/COPYING.LGPLv2.1 "$OUT/"
cd ..
rm -rf source build
echo "$STAMP" > "$OUT/.complete"
