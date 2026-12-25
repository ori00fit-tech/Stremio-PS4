// The functions of core/src/lib.rs.
#pragma once

#include <cstddef>
#include <cstdint>

extern "C" {
uint32_t core_thread_calls();
uint32_t core_hash_map();
int32_t core_manifest_catalogs(const uint8_t* data, size_t size);
int32_t core_manifest_has_streams(const uint8_t* data, size_t size);
}
