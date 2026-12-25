//! Small steps from "Rust runs" to "stremio-core works", called one by one so that
//! the log shows how far the console got. See stremio_core.h.
use std::cell::Cell;
use std::collections::HashMap;

use stremio_core::types::addon::{Manifest, ResourcePath};

thread_local!(static CALLS: Cell<u32> = const { Cell::new(0) });

/// How often this thread has called it: every thread has to start at 1.
#[no_mangle]
pub extern "C" fn core_thread_calls() -> u32 {
    CALLS.with(|calls| {
        calls.set(calls.get() + 1);
        calls.get()
    })
}

/// Hash maps need random numbers from the system. Returns 499500.
#[no_mangle]
pub extern "C" fn core_hash_map() -> u32 {
    let map: HashMap<String, u32> = (0..1000).map(|n| (n.to_string(), n)).collect();
    (0..1000).filter_map(|n: u32| map.get(&n.to_string())).sum()
}

/// Reads an add-on manifest the way Stremio does. Returns the number of catalogs, or
/// -1 when it is refused.
///
/// # Safety
/// `data` must point to `size` readable bytes.
#[no_mangle]
pub unsafe extern "C" fn core_manifest_catalogs(data: *const u8, size: usize) -> i32 {
    let bytes = std::slice::from_raw_parts(data, size);
    serde_json::from_slice::<Manifest>(bytes).map_or(-1, |m| m.catalogs.len() as i32)
}

/// 1 when the manifest says that it has streams for the film `tt0032138`, 0 when not,
/// -1 when it is refused.
///
/// # Safety
/// As for `core_manifest_catalogs`.
#[no_mangle]
pub unsafe extern "C" fn core_manifest_has_streams(data: *const u8, size: usize) -> i32 {
    let bytes = std::slice::from_raw_parts(data, size);
    let path = ResourcePath::without_extra("stream", "movie", "tt0032138");
    serde_json::from_slice::<Manifest>(bytes).map_or(-1, |m| m.is_resource_supported(&path) as i32)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    #[allow(clippy::redundant_closure)] // an extern "C" function is not FnOnce
    fn steps() {
        assert_eq!((core_thread_calls(), core_thread_calls()), (1, 2));
        assert_eq!(std::thread::spawn(|| core_thread_calls()).join().unwrap(), 1);
        assert_eq!(core_hash_map(), 499500);
        let manifest = include_bytes!("../../assets/m0/manifest.json");
        unsafe {
            assert_eq!(core_manifest_catalogs(manifest.as_ptr(), manifest.len()), 1);
            assert_eq!(core_manifest_has_streams(manifest.as_ptr(), manifest.len()), 1);
            assert_eq!(core_manifest_catalogs(manifest.as_ptr(), 20), -1);
        }
    }
}
