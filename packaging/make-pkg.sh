#!/usr/bin/env bash
# Usage: make-pkg.sh <sdk> <app.elf> <output.pkg> [test files...]
set -euo pipefail

TITLE="Stremio PS4" TITLE_ID="STRM00001"
CONTENT_ID="IV0000-${TITLE_ID}_00-STREMIOPS4000000"
# Increases with every release. The console still says "Package already installed" over an
# older one: that has to be deleted first. 1.21.2 is 04.12, 1.22.0 would be 04.20: up to 0.5.3 VERSION was always 01.00.
APP_VER="04.12"

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
SDK="$1" ELF="$2" OUT="$3"
shift 3
BIN="$SDK/bin/linux"
STAGE="$(dirname "$OUT")/stage"

export OO_PS4_TOOLCHAIN="$SDK"  # create-fself reads the stub libraries from here

pkgtool() {
  DOTNET_SYSTEM_GLOBALIZATION_INVARIANT=1 LD_LIBRARY_PATH="$BIN" "$BIN/PkgTool.Core" "$@"
}
sfo() { pkgtool sfo_setentry sce_sys/param.sfo "$1" --type "$2" --maxsize "$3" --value "$4"; }

# Only calls (JUMP_SLOT) into system libraries can wait until the library is
# loaded; any other symbol relocation has to resolve before main() runs.
if llvm-readelf -rW "$ELF" | grep R_X86_64_ | grep -vE 'R_X86_64_(JUMP_SLOT|RELATIVE) '; then
  echo "ELF needs the address of a system library function at start-up" >&2
  exit 1
fi

# These read musl's per-thread data, which the console's threads do not have.
if llvm-nm "$ELF" | grep -E ' [Tt] (strftime|strerror_r)$'; then
  echo "ELF contains libc functions that crash on the console" >&2
  exit 1
fi

rm -rf "$STAGE"
mkdir -p "$STAGE"/{sce_sys/about,sce_module,assets/m0}
"$BIN/create-fself" -in="$ELF" -out="${ELF%.elf}.oelf" --eboot "$STAGE/eboot.bin" \
  --paid 0x3800000000000011
python3 "$ROOT/packaging/check-oelf.py" "${ELF%.elf}.oelf"
cp "$SDK"/modules/{libc,libSceFios2}.prx "$STAGE/sce_module/"
cp "$SDK/modules/right.sprx" "$STAGE/sce_sys/about/"
cp "$ROOT/packaging/icon0.png" "$STAGE/sce_sys/"
cp -r "$ROOT/assets/fonts" "$STAGE/assets/"
cp -r "$ROOT/third_party/licenses" "$STAGE/assets/"
cp "$ROOT/assets/m0/manifest.json" "$@" "$STAGE/assets/m0/"

cd "$STAGE"
pkgtool sfo_new sce_sys/param.sfo
sfo APP_TYPE Integer 4 1
sfo APP_VER Utf8 8 "$APP_VER"
# 2: Cross confirms in the dialogs of the console, such as its keyboard, as it does in the
# app. With 0 it is Circle, and Cross closes them.
sfo ATTRIBUTE Integer 4 2
sfo CATEGORY Utf8 4 gd
sfo CONTENT_ID Utf8 48 "$CONTENT_ID"
sfo DOWNLOAD_DATA_SIZE Integer 4 0
sfo SYSTEM_VER Integer 4 0
sfo TITLE Utf8 128 "$TITLE"
sfo TITLE_ID Utf8 12 "$TITLE_ID"
sfo VERSION Utf8 8 "$APP_VER"

FILES="$(find . -type f -printf '%P ' | sed 's/ $//')"
"$BIN/create-gp4" -out pkg.gp4 --content-id="$CONTENT_ID" --files "$FILES"
pkgtool pkg_build pkg.gp4 . >/dev/null
REPORT="$(pkgtool pkg_validate --verbose "$CONTENT_ID.pkg")"
if ! grep -q '^\[OK\]' <<<"$REPORT" || grep '^\[' <<<"$REPORT" | grep -qv '^\[OK\]'; then
  echo "$REPORT" >&2
  echo "PKG validation failed" >&2
  exit 1
fi
mv "$CONTENT_ID.pkg" "$OUT"
echo "Built $OUT ($(grep -c '^\[OK\]' <<<"$REPORT") hashes and signatures verified)"
