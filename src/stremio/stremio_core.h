// The functions of core/src/lib.rs. Text is UTF-8 with a length, never terminated.
#pragma once

#include <cstddef>
#include <cstdint>

extern "C" {

// What the library needs from the outside. All of it is called on the thread that is
// inside core_run().
struct CoreHost {
    void* user;
    // Starts a request; core_fetch_done() has to follow, from any thread, also before
    // this returns. `body` is JSON, or empty for GET. `ahead`: no screen waits for it.
    void (*fetch)(void* user, uint64_t id, const char* method, size_t method_size, const char* url, size_t url_size,
                  const char* body, size_t body_size, bool ahead);
    // Hands the stored text to `sink`, or does not call it when there is none.
    void (*load)(void* user, const char* key, size_t key_size, void* sink,
                 void (*take)(void* sink, const char* data, size_t size));
    // Stores text, or forgets it when `data` is null. False when that failed.
    bool (*store)(void* user, const char* key, size_t key_size, const char* data, size_t size);
    // New content of one part of the application, as JSON: see core/src/view.rs.
    void (*state)(void* user, const char* part, size_t part_size, const char* json, size_t json_size);
    void (*log)(void* user, const char* text, size_t size);
};

// Runs the library until core_stop(). Only once in the life of the process.
void core_run(const CoreHost* host);
void core_stop();
// A command as JSON, see core/src/lib.rs. From any thread, also before core_run().
void core_command(const char* json, size_t size);
// The answer to a request; `status` 0 means that there was none and `body` says why.
void core_fetch_done(uint64_t id, uint32_t status, const char* body, size_t size);

}  // extern "C"
