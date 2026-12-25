# A small application of its own that shows whether Rust and stremio-core work on the
# console. Apart from the player, so that its failure cannot keep that from starting.
find_program(CARGO cargo REQUIRED)
# OpenOrbis comes with musl, so Rust's musl target fits.
set(CORE_LIB "${CMAKE_BINARY_DIR}/core/x86_64-unknown-linux-musl/release/libstremio_ps4_core.a")
add_custom_command(OUTPUT "${CORE_LIB}"
  COMMAND "${CMAKE_COMMAND}" -E env "RUSTFLAGS=-C relocation-model=pic -C target-cpu=btver2"
    "CARGO_TARGET_DIR=${CMAKE_BINARY_DIR}/core" "${CARGO}" build --quiet --release --locked
    --target x86_64-unknown-linux-musl --manifest-path "${CMAKE_SOURCE_DIR}/core/Cargo.toml"
  DEPENDS core/Cargo.toml core/Cargo.lock core/src/lib.rs VERBATIM)
add_custom_target(core_lib DEPENDS "${CORE_LIB}")

# Rust has thread-local data with initial values. OpenOrbis's script puts that in front
# of the read-only data, whose segment then starts in the middle of a page: the console
# refuses it (CE-41839-5). Behind .dynamic it is inside that segment. The console aligns
# the data to 32 bytes, so the linker has to count with that too.
file(READ "${PS4_SDK}/link.x" script)
set(old "\t.tls : {\n\t\t*(.tdata);\n\t\t*(.tbss);\n")
string(FIND "${script}" "${old}" found)
if(found EQUAL -1)
  message(FATAL_ERROR "link.x of OpenOrbis has changed, see packaging/core-test.cmake")
endif()
string(REPLACE "${old}" "\t.tls : ALIGN(0x20) {\n\t\t*(.tdata .tdata.*);\n\t\t*(.tbss .tbss.*);\n" script "${script}")
set(CORE_SCRIPT "${CMAKE_BINARY_DIR}/link-core.x")
file(WRITE "${CORE_SCRIPT}" "${script}")

add_executable(core_test src/stremio/core_test_ps4.cpp src/app/libc_ps4.cpp src/app/log_ps4.cpp)
set_target_properties(core_test PROPERTIES OUTPUT_NAME core-test SUFFIX .elf
  LINK_FLAGS "--script ${CORE_SCRIPT}" LINK_DEPENDS "${CORE_LIB};${CORE_SCRIPT}")
target_include_directories(core_test PRIVATE src)
target_compile_definitions(core_test PRIVATE APP_VERSION="${PROJECT_VERSION}" LOG_NAME="stremio-ps4-core.log")
add_dependencies(core_test core_lib)
# Functions wrapped: see core_test_ps4.cpp.
set(WRAPPED "")
foreach(name read write writev lseek close stat mmap munmap
    pthread_key_create pthread_key_delete pthread_setspecific)
  list(APPEND WRAPPED "--wrap=${name}")
endforeach()
target_link_libraries(core_test PRIVATE ${WRAPPED} "${CORE_LIB}" c++ c kernel SceSystemService)

set(CORE_PKG "${CMAKE_BINARY_DIR}/Stremio-Core-Test.pkg")
add_custom_command(OUTPUT "${CORE_PKG}"
  COMMAND "${CMAKE_SOURCE_DIR}/packaging/make-pkg.sh" core "${PS4_SDK}" "$<TARGET_FILE:core_test>" "${CORE_PKG}"
  DEPENDS core_test packaging/make-pkg.sh packaging/check-oelf.py packaging/icon0.png assets/m0/manifest.json VERBATIM)
add_custom_target(core_pkg ALL DEPENDS "${CORE_PKG}")
