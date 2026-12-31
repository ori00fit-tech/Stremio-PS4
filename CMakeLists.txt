cmake_minimum_required(VERSION 3.20)
project(stremio-ps4 VERSION 1.21.1 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()
add_compile_options(-Wall -Wextra)
# The console's library has std::abs for whole numbers only: a fraction becomes 0 there.
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
  add_compile_options(-Werror=absolute-value)
endif()
if(PS4)
  add_compile_definitions(PS4)  # OpenOrbis removes __FreeBSD__
endif()

# Everything that does not touch the console; also built and tested on the host.
set(CORE_SOURCES
  src/app/m0_screen.cpp
  src/app/player_view.cpp src/app/stage.cpp src/app/browse.cpp src/app/chapters.cpp src/app/taste.cpp
  src/app/settings.cpp
  src/app/films.cpp
  src/app/experience.cpp
  src/app/start_guard.cpp
  src/app/settings_screen.cpp
  src/app/shell.cpp
  src/app/sound_menu.cpp
  src/app/source_menu.cpp
  src/app/source_watch.cpp
  src/app/translation.cpp
  src/app/subtitle_menu.cpp
  src/network/block_cache.cpp
  src/network/disk_cache.cpp
  src/network/http_error.cpp
  src/network/troubled.cpp
  src/stremio/release.cpp
  src/network/web.cpp
  src/platform/files.cpp
  src/server/capacity.cpp
  src/server/local_server.cpp
  src/server/piece_buffer.cpp
  src/server/pretend_swarm.cpp
  src/server/socket.cpp
  src/player/frame_order.cpp
  src/player/run_check.cpp
  src/player/stretch.cpp
  src/player/hevc_sps.cpp
  src/player/inflate.cpp
  src/player/pgs.cpp
  src/player/subtitles.cpp
  src/player/timing.cpp
  src/player/vobsub.cpp
  src/player/yuv.cpp
  src/stremio/addons/manifest.cpp
  src/stremio/content.cpp
  src/torrent/heavy_check.cpp
  src/torrent/link.cpp
  src/torrent/metadata.cpp
  src/torrent/pretend_seeder.cpp
  src/torrent/sha1.cpp
  src/torrent/torrent.cpp
  src/torrent/trackers.cpp
  src/ui/arabic.cpp
  src/ui/canvas.cpp
  src/ui/icons.cpp
  src/ui/image.cpp
  src/ui/image_loader.cpp
  src/ui/utf8.cpp
  src/ui/words.cpp)

# The pictures of many add-ons are WebP.
file(GLOB WEBP_SOURCES CONFIGURE_DEPENDS third_party/webp/src/*/*.c)
add_library(webp STATIC ${WEBP_SOURCES})
target_include_directories(webp PRIVATE third_party/webp)
target_compile_options(webp PRIVATE -w -O2)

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
  target_link_libraries(core_tests PRIVATE webp)
  add_test(NAME core_tests COMMAND core_tests)

  # The whole application except the player, for looking at the screens: see
  # tests/simulator.cpp. Not a test, it needs the network.
  find_program(CARGO cargo)
  if(CARGO)
    set(CORE_LIB "${CMAKE_BINARY_DIR}/core/release/libstremio_ps4_core.a")
    file(GLOB CORE_FILES CONFIGURE_DEPENDS core/src/* core/Cargo.* addon/manifest.json)
    add_custom_command(OUTPUT "${CORE_LIB}"
      COMMAND "${CMAKE_COMMAND}" -E env "CARGO_TARGET_DIR=${CMAKE_BINARY_DIR}/core"
        CARGO_PROFILE_RELEASE_LTO=off CARGO_PROFILE_RELEASE_CODEGEN_UNITS=16 "${CARGO}" build --quiet --release
        --locked --manifest-path "${CMAKE_SOURCE_DIR}/core/Cargo.toml"
      DEPENDS ${CORE_FILES} VERBATIM)
    add_custom_target(host_core DEPENDS "${CORE_LIB}")
    add_executable(simulator EXCLUDE_FROM_ALL tests/simulator.cpp src/stremio/service.cpp ${CORE_SOURCES})
    add_dependencies(simulator host_core)
    target_include_directories(simulator PRIVATE src)
    target_include_directories(simulator SYSTEM PRIVATE third_party)
    target_compile_definitions(simulator PRIVATE SOURCE_DIR="${CMAKE_SOURCE_DIR}")
    target_link_libraries(simulator PRIVATE webp "${CORE_LIB}" pthread dl m)
  endif()

  # scripts/build-ffmpeg.sh host .toolchain/ffmpeg-host
  set(HOST_FFMPEG "${CMAKE_SOURCE_DIR}/.toolchain/ffmpeg-host")
  if(EXISTS "${HOST_FFMPEG}/.complete")
    add_executable(demuxer_tests tests/demuxer_tests.cpp src/player/demuxer.cpp src/player/hevc_sps.cpp src/player/inflate.cpp src/player/vobsub.cpp
      src/player/pgs.cpp src/player/subtitles.cpp
 src/player/timing.cpp
      src/ui/utf8.cpp)
    target_include_directories(demuxer_tests PRIVATE src)
    target_include_directories(demuxer_tests SYSTEM PRIVATE "${HOST_FFMPEG}/include")
    target_compile_options(demuxer_tests PRIVATE -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all)
    target_link_options(demuxer_tests PRIVATE -fsanitize=address,undefined)
    target_link_libraries(demuxer_tests PRIVATE "${HOST_FFMPEG}/lib/libavformat.a" "${HOST_FFMPEG}/lib/libavcodec.a"
      "${HOST_FFMPEG}/lib/libswresample.a" "${HOST_FFMPEG}/lib/libavutil.a" m)
    set(TRACKS "${CMAKE_BINARY_DIR}/tracks.mkv")
    add_custom_command(OUTPUT "${TRACKS}" "${CMAKE_BINARY_DIR}/font.mkv"
      COMMAND "${CMAKE_SOURCE_DIR}/scripts/make-tracks-clip.sh" "${TRACKS}" "${CMAKE_BINARY_DIR}/tracks.srt" 320x180 "${CMAKE_BINARY_DIR}/font.mkv"
      DEPENDS "${CMAKE_SOURCE_DIR}/scripts/make-tracks-clip.sh" VERBATIM)
    add_custom_target(tracks_clip ALL DEPENDS "${TRACKS}")
    add_test(NAME demuxer_tests COMMAND demuxer_tests "${CMAKE_SOURCE_DIR}/testdata" "${CMAKE_BINARY_DIR}")
  else()
    message(STATUS "Demuxer tests skipped: no FFmpeg for the host")
  endif()
endif()
