cmake_minimum_required(VERSION 3.20)
project(stremio-ps4 VERSION 0.2.1 LANGUAGES CXX)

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
  src/network/relay_http.cpp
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
endif()
