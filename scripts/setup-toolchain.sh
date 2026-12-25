#!/usr/bin/env bash
# Builds a complete OpenOrbis toolchain from pinned sources.
#
#   scripts/setup-toolchain.sh [install-dir]      (default: <repo>/.toolchain)
#
# Needs: git clang lld llvm cmake make go python3. Only PkgTool.Core is a
# prebuilt binary; it is taken from the official OpenOrbis Docker image.
# We build from source because the last published Docker image (v0.5.1, 2020)
# has a libc that issues raw syscalls instead of going through libkernel.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
SDK="$(realpath -m "${1:-$ROOT/.toolchain}")"
SRC="$SDK/.src"
JOBS="$(nproc)"
STAMP="$SDK/.complete"
VERSION="$(cat "$ROOT/scripts/setup-toolchain.sh" "$ROOT/scripts/fetch-pkgtool.py" | sha256sum | cut -d' ' -f1)"

if [ -f "$STAMP" ] && [ "$(cat "$STAMP")" = "$VERSION" ]; then
  echo "Toolchain already installed in $SDK"
  exit 0
fi

for tool in git clang clang++ ld.lld llvm-ar cmake make go python3; do
  command -v "$tool" >/dev/null || { echo "missing tool: $tool" >&2; exit 1; }
done

# fetch <github owner/repo> <commit> <dir> [sparse paths...]
fetch() {
  local repo="$1" commit="$2" dir="$SRC/$3"; shift 3
  if [ "$(git -C "$dir" rev-parse HEAD 2>/dev/null || true)" = "$commit" ]; then return; fi
  rm -rf "$dir"; mkdir -p "$dir"
  git -C "$dir" init -q
  git -C "$dir" remote add origin "https://github.com/$repo"
  if [ $# -gt 0 ]; then git -C "$dir" sparse-checkout set "$@"; fi
  git -C "$dir" fetch -q --depth 1 --filter=blob:none origin "$commit"
  git -C "$dir" checkout -q "$commit"
}

echo "==> Fetching sources"
export GIT_LFS_SKIP_SMUDGE=1
mkdir -p "$SRC"
fetch OpenOrbis/OpenOrbis-PS4-Toolchain 0a1aaf9dd4a92695538bdeb09fb056d06dd11725 sdk
fetch OpenOrbis/musl          2b0bb8ce2fa64ac255cb656785729d159a5f074c musl
fetch OpenOrbis/create-fself  f2da6229684ce320f673c06fceac9c218f621788 create-fself
fetch OpenOrbis/create-gp4    bf8e66e9e9bdd92e41e1697893bc8098a151fa24 create-gp4
fetch OpenOrbis/orbis-lib-gen 8443a656ba40a6c6212ac2e03164019d78268131 orbis-lib-gen
fetch idc/ps4libdoc           62d172c83a819234a8bf61a89c10ae781669a67b ps4libdoc
fetch OpenOrbis/llvm-project  e0aade4a364a5300d71aaea573a466c4aac5face llvm-project \
      libcxx libcxxabi libunwind compiler-rt llvm/cmake

echo "==> Installing headers and tools"
rm -f "$STAMP"
mkdir -p "$SDK/bin/linux" "$SDK/lib" "$SDK/modules" "$SDK/include"
cp -r "$SRC/sdk/include/." "$SDK/include/"
cp "$SRC/sdk/link.x" "$SDK/link.x"
export CGO_ENABLED=0
(cd "$SRC/create-fself/cmd/create-fself" &&
  go build -modfile=go-linux.mod -o "$SDK/bin/linux/create-fself")
(cd "$SRC/create-gp4/cmd/create-gp4" && go build -o "$SDK/bin/linux/create-gp4")
[ -f "$SDK/bin/linux/libcrypto.so.1.1" ] ||
  python3 "$ROOT/scripts/fetch-pkgtool.py" "$SDK/bin/linux"

echo "==> Building musl"
FLAGS="-fPIC -DPS4 -D_LIBUNWIND_IS_BAREMETAL=1"
if [ ! -f "$SDK/.musl/lib/libc.a" ]; then
(cd "$SRC/musl" &&
  ./configure --target=x86_64-scei-ps4 --disable-shared CC=clang \
    CFLAGS="$FLAGS" --prefix="$SDK/.musl" >/dev/null &&
  make -j"$JOBS" >"$SRC/musl.log" 2>&1 && make install >/dev/null)
fi
cp -r "$SDK/.musl/include/." "$SDK/include/"
cp -r "$SDK/.musl/lib/." "$SDK/lib/"
clang -fPIC -c "$SRC/sdk/src/crt/crtlib.c" -o "$SDK/lib/crtlib.o"

echo "==> Building library stubs"
if [ ! -f "$SDK/lib/libSceAvPlayer.so" ]; then
(cd "$SRC/orbis-lib-gen" && rm -rf build &&
  python3 generate.py "$SRC/ps4libdoc/system/common/lib" >/dev/null &&
  python3 gen_makefile.py >/dev/null &&
  make -C build -j"$JOBS" >"$SRC/stubs.log" 2>&1)
rm -f "$SRC/orbis-lib-gen/build/out/libc.so"
cp -r "$SRC/orbis-lib-gen/build/out/." "$SDK/lib/"
fi

echo "==> Building compiler-rt, libunwind, libc++abi, libc++"
LLVM="$SRC/llvm-project"
TARGET="--target=x86_64-pc-freebsd12-elf"
INC="$TARGET $FLAGS -O2 -isysroot $SDK -isystem $SDK/include -w"
build_rt() { # <component> <source subdir> <cmake args...>
  local name="$1" dir="$2"; shift 2
  rm -rf "$SRC/build-$name"
  cmake -S "$LLVM/$dir" -B "$SRC/build-$name" -Wno-dev \
    -DCMAKE_POLICY_VERSION_MINIMUM=3.5 -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_TRY_COMPILE_TARGET_TYPE=STATIC_LIBRARY \
    -DCMAKE_SYSTEM_NAME=FreeBSD -DCMAKE_SYSTEM_PROCESSOR=x86_64 \
    -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ \
    -DCMAKE_AR="$(command -v llvm-ar)" -DCMAKE_RANLIB="$(command -v llvm-ranlib)" \
    -DCMAKE_C_FLAGS="$INC" -DCMAKE_CXX_FLAGS="$INC -D_GNU_SOURCE" -DCMAKE_ASM_FLAGS="$INC" \
    -DLLVM_PATH="$LLVM/llvm" -DLLVM_COMPILER_CHECKED=ON "$@" >"$SRC/build-$name.log" 2>&1 &&
  cmake --build "$SRC/build-$name" -j"$JOBS" >>"$SRC/build-$name.log" 2>&1 ||
    { tail -40 "$SRC/build-$name.log" >&2; echo "failed: $name" >&2; exit 1; }
}
build_rt compiler-rt compiler-rt/lib/builtins \
  -DCOMPILER_RT_DEFAULT_TARGET_TRIPLE=x86_64-scei-ps4 -DLLVM_CONFIG_PATH= \
  -DCOMPILER_RT_BAREMETAL_BUILD=YES
build_rt libunwind libunwind -DLIBUNWIND_USE_COMPILER_RT=YES \
  -DLIBUNWIND_ENABLE_STATIC=ON -DLIBUNWIND_ENABLE_SHARED=OFF
build_rt libcxxabi libcxxabi -DLIBCXXABI_ENABLE_SHARED=NO -DLIBCXXABI_ENABLE_STATIC=YES \
  -DLIBCXXABI_ENABLE_EXCEPTIONS=YES -DLIBCXXABI_USE_COMPILER_RT=YES \
  -DLIBCXXABI_USE_LLVM_UNWINDER=YES -DLIBCXXABI_ENABLE_PIC=YES \
  -DLIBCXXABI_LIBUNWIND_PATH="$LLVM/libunwind" \
  -DLIBCXXABI_LIBCXX_INCLUDES="$LLVM/libcxx/include"
build_rt libcxx libcxx -DLIBCXX_ENABLE_RTTI=YES -DLIBCXX_HAS_MUSL_LIBC=YES \
  -DLIBCXX_ENABLE_SHARED=NO -DLIBCXX_INCLUDE_BENCHMARKS=OFF \
  -DLIBCXX_INCLUDE_TESTS=OFF -DLIBCXX_CXX_ABI=libcxxabi \
  -DLIBCXX_CXX_ABI_INCLUDE_PATHS="$LLVM/libcxxabi/include" \
  -DLIBCXX_CXX_ABI_LIBRARY_PATH="$SRC/build-libcxxabi/lib"

merge() { # <output> <inputs...>
  local out="$1"; shift
  rm -f "$out.tmp"
  { echo "CREATE $out.tmp"; printf 'ADDLIB %s\n' "$@"; echo SAVE; echo END; } | llvm-ar -M
  mv "$out.tmp" "$out"
}
merge "$SDK/lib/libc++.a" "$SRC/build-libunwind/lib/libunwind.a" \
  "$SRC/build-libcxxabi/lib/libc++abi.a" "$SRC/build-libcxx/lib/libc++.a"
merge "$SDK/lib/libc.a" "$SDK/.musl/lib/libc.a" \
  "$(find "$SRC/build-compiler-rt" -name 'libclang_rt.builtins-x86_64.a')"
rm -rf "$SDK/include/c++" && mkdir -p "$SDK/include/c++"
cp -r "$LLVM/libcxx/include" "$SDK/include/c++/v1"
# The generated __config records that libc is musl; the stock one assumes FreeBSD.
cp "$SRC/build-libcxx/__generated_config" "$SDK/include/c++/v1/__config"

echo "==> Building stub modules (libc.prx, libSceFios2.prx, right.sprx)"
export OO_PS4_TOOLCHAIN="$SDK"
for module in libc libSceFios2 right; do
  make -C "$SRC/sdk/src/modules/$module" clean all >"$SRC/module-$module.log" 2>&1 ||
    make -C "$SRC/sdk/src/modules/$module" >"$SRC/module-$module.log" 2>&1 ||
    { tail -30 "$SRC/module-$module.log" >&2; exit 1; }
done
cp "$SRC/sdk/src/modules/libc/libc.prx" "$SRC/sdk/src/modules/libSceFios2/libSceFios2.prx" \
   "$SRC/sdk/src/modules/right/right.sprx" "$SDK/modules/"

echo "$VERSION" >"$STAMP"
echo "Toolchain ready: export OO_PS4_TOOLCHAIN=$SDK"
