# eboot.bin and PKG for the PS4. Included from the top-level CMakeLists.txt.
set(FFMPEG "${PS4_SDK}/ffmpeg")
if(NOT EXISTS "${FFMPEG}/.complete")
  message(FATAL_ERROR "FFmpeg not found. Run scripts/build-ffmpeg.sh ps4 .toolchain/ffmpeg .toolchain")
endif()

# --- stremio-core
find_program(CARGO cargo REQUIRED)
# OpenOrbis comes with musl, so Rust's musl target fits.
set(CORE_LIB "${CMAKE_BINARY_DIR}/core/x86_64-unknown-linux-musl/release/libstremio_ps4_core.a")
file(GLOB CORE_FILES CONFIGURE_DEPENDS core/src/* core/Cargo.* addon/manifest.json)
add_custom_command(OUTPUT "${CORE_LIB}"
  COMMAND "${CMAKE_COMMAND}" -E env "RUSTFLAGS=-C relocation-model=pic -C target-cpu=btver2"
    "CARGO_TARGET_DIR=${CMAKE_BINARY_DIR}/core" "${CARGO}" build --quiet --release --locked
    --target x86_64-unknown-linux-musl --manifest-path "${CMAKE_SOURCE_DIR}/core/Cargo.toml"
  DEPENDS ${CORE_FILES} VERBATIM)
add_custom_target(core_lib DEPENDS "${CORE_LIB}")

# Rust has thread-local data with initial values. OpenOrbis's script puts that in front
# of the read-only data, whose segment then starts in the middle of a page: the console
# refuses it (CE-41839-5). Behind .dynamic it is inside that segment. The console aligns
# the data to 32 bytes, so the linker has to count with that too.
file(READ "${PS4_SDK}/link.x" script)
set(old "\t.tls : {\n\t\t*(.tdata);\n\t\t*(.tbss);\n")
string(FIND "${script}" "${old}" found)
if(found EQUAL -1)
  message(FATAL_ERROR "link.x of OpenOrbis has changed, see packaging/package.cmake")
endif()
string(REPLACE "${old}" "\t.tls : ALIGN(0x20) {\n\t\t*(.tdata .tdata.*);\n\t\t*(.tbss .tbss.*);\n" script "${script}")
set(CORE_SCRIPT "${CMAKE_BINARY_DIR}/link-core.x")
file(WRITE "${CORE_SCRIPT}" "${script}")

# Functions led through src/platform/rust_ps4.cpp.
set(WRAPPED "")
foreach(name read write writev lseek close stat mmap munmap
    pthread_key_create pthread_key_delete pthread_setspecific sched_yield clock_gettime)
  list(APPEND WRAPPED "--wrap=${name}")
endforeach()

add_executable(app
  ${CORE_SOURCES}
  src/app/crash_ps4.cpp
  src/app/log_ps4.cpp
  src/app/main_ps4.cpp
  src/app/player_screen_ps4.cpp
  src/app/test_screen_ps4.cpp
  src/app/libc_ps4.cpp
  src/input/keyboard_ps4.cpp
  src/input/pad_ps4.cpp
  src/network/http_ps4.cpp
  src/network/network_io_ps4.cpp
  src/network/remote_file_ps4.cpp
  src/network/timing_ps4.cpp
  src/network/web_ps4.cpp
  src/platform/rust_ps4.cpp
  src/player/converter_ps4.cpp
  src/player/demuxer.cpp
  src/player/engine_ps4.cpp
  src/player/local_io_ps4.cpp
  src/player/videodec2_ps4.cpp
  src/stremio/service.cpp
  src/ui/display_ps4.cpp)
set_target_properties(app PROPERTIES OUTPUT_NAME stremio-ps4 SUFFIX .elf
  LINK_FLAGS "--script ${CORE_SCRIPT}" LINK_DEPENDS "${CORE_LIB};${CORE_SCRIPT}")
add_dependencies(app core_lib)
target_include_directories(app PRIVATE src)
target_include_directories(app SYSTEM PRIVATE third_party)
target_compile_definitions(app PRIVATE APP_VERSION="${PROJECT_VERSION}")
target_include_directories(app SYSTEM PRIVATE "${FFMPEG}/include")
target_link_libraries(app PRIVATE ${WRAPPED} "${CORE_LIB}" webp "${FFMPEG}/lib/libavformat.a" "${FFMPEG}/lib/libavcodec.a"
  "${FFMPEG}/lib/libswresample.a" "${FFMPEG}/lib/libavutil.a" c++ c kernel SceVideoOut ScePad SceUserService SceSystemService
  SceSysmodule SceNet SceSsl SceHttp SceAudioOut SceImeDialog)

set(TRACKS "${CMAKE_BINARY_DIR}/tracks.mkv" "${CMAKE_BINARY_DIR}/tracks.srt")
add_custom_command(OUTPUT ${TRACKS}
  COMMAND "${CMAKE_SOURCE_DIR}/scripts/make-tracks-clip.sh" ${TRACKS}
  DEPENDS "${CMAKE_SOURCE_DIR}/scripts/make-tracks-clip.sh" VERBATIM)

set(PKG "${CMAKE_BINARY_DIR}/Stremio-PS4.pkg")
file(GLOB PACKAGED_ASSETS CONFIGURE_DEPENDS assets/fonts/* assets/m0/*)
add_custom_command(OUTPUT "${PKG}"
  COMMAND "${CMAKE_SOURCE_DIR}/packaging/make-pkg.sh" "${PS4_SDK}" "$<TARGET_FILE:app>" "${PKG}" ${TRACKS}
  DEPENDS app ${TRACKS} packaging/make-pkg.sh packaging/check-oelf.py packaging/icon0.png ${PACKAGED_ASSETS} VERBATIM)
add_custom_target(pkg ALL DEPENDS "${PKG}")
