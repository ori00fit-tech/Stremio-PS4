#!/usr/bin/env bash
# Usage: symbolize.sh <stremio-ps4.elf> <address...>
# Names the functions at the code addresses of a crash report. The ELF file must be
# the one of that very build: CI keeps it next to the PKG.
set -euo pipefail
ELF="$1"
shift
for address in "$@"; do echo "$address $(llvm-symbolizer --obj="$ELF" --functions --demangle "$address" | head -n 1)"; done
