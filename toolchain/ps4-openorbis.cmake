# CMake toolchain file for the PS4 (OpenOrbis).
# The SDK is taken from $OO_PS4_TOOLCHAIN or <repo>/.toolchain.
set(CMAKE_SYSTEM_NAME Generic)
set(CMAKE_SYSTEM_PROCESSOR x86_64)
set(PS4 TRUE)

if(DEFINED ENV{OO_PS4_TOOLCHAIN})
  file(TO_CMAKE_PATH "$ENV{OO_PS4_TOOLCHAIN}" PS4_SDK)
else()
  get_filename_component(PS4_SDK "${CMAKE_CURRENT_LIST_DIR}/../.toolchain" ABSOLUTE)
endif()
if(NOT EXISTS "${PS4_SDK}/link.x")
  message(FATAL_ERROR "OpenOrbis SDK not found in ${PS4_SDK}. Run scripts/setup-toolchain.sh")
endif()

set(CMAKE_C_COMPILER clang)
set(CMAKE_CXX_COMPILER clang++)
set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)

set(flags "--target=x86_64-pc-freebsd12-elf -march=btver2 -fPIC -funwind-tables -D_GNU_SOURCE")
set(flags "${flags} -isysroot ${PS4_SDK} -isystem ${PS4_SDK}/include")
set(CMAKE_C_FLAGS_INIT "${flags}")
# musl's locks and libc++'s guards are only relied on from the main thread.
set(CMAKE_CXX_FLAGS_INIT "${flags} -nostdinc++ -isystem ${PS4_SDK}/include/c++/v1 -fno-threadsafe-statics")

# Every target names its linker script in LINK_FLAGS.
find_program(PS4_LD NAMES ld.lld REQUIRED)
set(CMAKE_CXX_LINK_EXECUTABLE
  "${PS4_LD} -m elf_x86_64 -pie <LINK_FLAGS> --eh-frame-hdr <OBJECTS> -o <TARGET> -L${PS4_SDK}/lib <LINK_LIBRARIES> ${PS4_SDK}/lib/crt1.o")
