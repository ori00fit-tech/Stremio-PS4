cmake_minimum_required(VERSION 3.20)
project(stremio-ps4 VERSION 0.3.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()
add_compile_options(-Wall -Wextra)

# Everything that does not touch the console; also built and tested on the host.
set(CORE_SOURCES
  src/app/m0_screen.cpp
  src/network/block_cache.cpp
  src/network/http_error.cpp
  src/player/frame_order.cpp
  src/player/h264.cpp
  src/player/media_heap.cpp
  src/player/run_check.cpp
  src/player/yuv.cpp
  src/stremio/addons/manifest.cpp
  src/ui/canvas.cpp)

if(PS4)
  include(packaging/package.cmake)
else()
  enable_testing()
  add_executable(core_tests tests/core_tests.cpp ${CORE_SOURCES})
  target_include_directories(core_tests PRIVATE src)
  target_include_directories(core_tests SYSTEM PRIVATE third_party)
  target_compile_definitions(core_tests PRIVATE SOURCE_DIR="${CMAKE_SOURCE_DIR}")
  target_compile_options(core_tests PRIVATE -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all)
  target_link_options(core_tests PRIVATE -fsanitize=address,undefined)
  add_test(NAME core_tests COMMAND core_tests)

  # scripts/build-ffmpeg.sh host .toolchain/ffmpeg-host
  set(HOST_FFMPEG "${CMAKE_SOURCE_DIR}/.toolchain/ffmpeg-host")
  if(EXISTS "${HOST_FFMPEG}/.complete")
    add_executable(demuxer_tests tests/demuxer_tests.cpp src/player/demuxer.cpp)
    target_include_directories(demuxer_tests PRIVATE src)
    target_include_directories(demuxer_tests SYSTEM PRIVATE "${HOST_FFMPEG}/include")
    target_compile_options(demuxer_tests PRIVATE -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all)
    target_link_options(demuxer_tests PRIVATE -fsanitize=address,undefined)
    target_link_libraries(demuxer_tests PRIVATE "${HOST_FFMPEG}/lib/libavformat.a" "${HOST_FFMPEG}/lib/libavcodec.a"
      "${HOST_FFMPEG}/lib/libswresample.a" "${HOST_FFMPEG}/lib/libavutil.a" m)
    add_test(NAME demuxer_tests COMMAND demuxer_tests "${CMAKE_SOURCE_DIR}/testdata")
  else()
    message(STATUS "Demuxer tests skipped: no FFmpeg for the host")
  endif()
endif()
