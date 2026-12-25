#pragma once

namespace platform {
// Call before any other thread runs Rust code.
void prepare_rust();
}  // namespace platform
