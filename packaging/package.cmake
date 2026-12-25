# eboot.bin and PKG for the PS4. Included from the top-level CMakeLists.txt.
set(FFMPEG "${PS4_SDK}/ffmpeg")
if(NOT EXISTS "${FFMPEG}/.complete")
  message(FATAL_ERROR "FFmpeg not found. Run scripts/build-ffmpeg.sh ps4 .toolchain/ffmpeg .toolchain")
endif()

add_executable(app
  ${CORE_SOURCES}
  src/app/crash_ps4.cpp
  src/app/log_ps4.cpp
  src/app/main_ps4.cpp
  src/app/libc_ps4.cpp
  src/input/keyboard_ps4.cpp
  src/input/pad_ps4.cpp
  src/network/http_ps4.cpp
  src/network/network_io_ps4.cpp
  src/network/remote_file_ps4.cpp
  src/network/timing_ps4.cpp
  src/player/converter_ps4.cpp
  src/player/demuxer.cpp
  src/player/engine_ps4.cpp
  src/player/local_io_ps4.cpp
  src/player/videodec2_ps4.cpp
  src/ui/display_ps4.cpp)
set_target_properties(app PROPERTIES OUTPUT_NAME stremio-ps4 SUFFIX .elf
  LINK_FLAGS "--script ${PS4_SDK}/link.x")
target_include_directories(app PRIVATE src)
target_include_directories(app SYSTEM PRIVATE third_party)
target_compile_definitions(app PRIVATE APP_VERSION="${PROJECT_VERSION}")
target_include_directories(app SYSTEM PRIVATE "${FFMPEG}/include")
target_link_libraries(app PRIVATE "${FFMPEG}/lib/libavformat.a" "${FFMPEG}/lib/libavcodec.a"
  "${FFMPEG}/lib/libswresample.a" "${FFMPEG}/lib/libavutil.a" c++ c kernel SceVideoOut ScePad SceUserService SceSystemService
  SceSysmodule SceNet SceSsl SceHttp SceAudioOut SceImeDialog)

set(CLIP "${CMAKE_BINARY_DIR}/test.mp4")
add_custom_command(OUTPUT "${CLIP}"
  COMMAND "${CMAKE_SOURCE_DIR}/scripts/make-test-clip.sh" "${CLIP}"
  DEPENDS "${CMAKE_SOURCE_DIR}/scripts/make-test-clip.sh" VERBATIM)

set(STREAM "${CMAKE_BINARY_DIR}/test.h264")
set(INDEX "${CMAKE_BINARY_DIR}/test.index")
add_custom_command(OUTPUT "${STREAM}" "${INDEX}"
  COMMAND "${CMAKE_SOURCE_DIR}/scripts/make-h264-test.sh" "${CLIP}" "${STREAM}" "${INDEX}"
  DEPENDS "${CLIP}" "${CMAKE_SOURCE_DIR}/scripts/make-h264-test.sh" VERBATIM)

set(HEVC "${CMAKE_BINARY_DIR}/hevc.h265" "${CMAKE_BINARY_DIR}/hevc.index")
set(HEVC10 "${CMAKE_BINARY_DIR}/hevc10.h265" "${CMAKE_BINARY_DIR}/hevc10.index")
set(TRACKS "${CMAKE_BINARY_DIR}/tracks.mkv" "${CMAKE_BINARY_DIR}/tracks.srt")
add_custom_command(OUTPUT ${HEVC}
  COMMAND "${CMAKE_SOURCE_DIR}/scripts/make-hevc-test.sh" 8 ${HEVC}
  DEPENDS "${CMAKE_SOURCE_DIR}/scripts/make-hevc-test.sh" VERBATIM)
add_custom_command(OUTPUT ${HEVC10}
  COMMAND "${CMAKE_SOURCE_DIR}/scripts/make-hevc-test.sh" 10 ${HEVC10}
  DEPENDS "${CMAKE_SOURCE_DIR}/scripts/make-hevc-test.sh" VERBATIM)
add_custom_command(OUTPUT ${TRACKS}
  COMMAND "${CMAKE_SOURCE_DIR}/scripts/make-tracks-clip.sh" ${TRACKS}
  DEPENDS "${CMAKE_SOURCE_DIR}/scripts/make-tracks-clip.sh" VERBATIM)
set(TEST_FILES "${STREAM}" "${INDEX}" ${HEVC} ${HEVC10} ${TRACKS})

set(PKG "${CMAKE_BINARY_DIR}/Stremio-PS4.pkg")
file(GLOB PACKAGED_ASSETS CONFIGURE_DEPENDS assets/fonts/* assets/m0/*)
add_custom_command(OUTPUT "${PKG}"
  COMMAND "${CMAKE_SOURCE_DIR}/packaging/make-pkg.sh" app "${PS4_SDK}" "$<TARGET_FILE:app>" "${PKG}" ${TEST_FILES}
  DEPENDS app ${TEST_FILES} packaging/make-pkg.sh packaging/check-oelf.py packaging/icon0.png ${PACKAGED_ASSETS} VERBATIM)
add_custom_target(pkg ALL DEPENDS "${PKG}")

include(packaging/core-test.cmake)
