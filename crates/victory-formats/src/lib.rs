//! Platform-level data formats, shared by every Xbox Series title.
//!
//! Each module is pure (bytes in, bytes out, no I/O): [`texture`] (the
//! GPU's tiled texture layouts and copies to and from linear rows). Planned:
//! BCPack textures, audio codecs (XMA2, Opus), and the zlib streams used by
//! hardware decompression.

pub mod bcpack;
pub mod texture;
pub mod xma;
/// Experimental admission policy shared by the existing upload and storage workers.
pub mod preload {
    #[cfg(all(windows, feature = "hybrid-preload"))]
    pub use experimental_memory::preload::{TextureRam, cache_read, cache_write, charge, workers};
    #[cfg(not(all(windows, feature = "hybrid-preload")))]
    pub fn workers() -> u32 {
        0
    }
    #[cfg(not(all(windows, feature = "hybrid-preload")))]
    pub fn charge(source: u64, staging: u64) -> u64 {
        source.saturating_add(staging)
    }
    pub fn enabled() -> bool {
        #[cfg(all(windows, feature = "hybrid-preload"))]
        return experimental_memory::preload::requested();
        #[cfg(not(all(windows, feature = "hybrid-preload")))]
        false
    }

    pub fn upload_limit(depth: u32, pressure: bool, room: bool, urgent: bool) -> u64 {
        #[cfg(all(windows, feature = "hybrid-preload"))]
        return experimental_memory::preload::upload_limit(depth, pressure, room, urgent);
        #[cfg(not(all(windows, feature = "hybrid-preload")))]
        {
            let _ = (depth, pressure, room, urgent);
            0
        }
    }
}
