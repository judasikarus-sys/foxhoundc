use std::sync::OnceLock;

pub struct TextureRam(std::ptr::NonNull<std::ffi::c_void>);

// SAFETY: the cache serializes access to its owned buffers and never
// exports a pointer into an entry.
unsafe impl Send for TextureRam {}
// SAFETY: reads, writes and statistics take the native cache's mutex.
unsafe impl Sync for TextureRam {}

impl TextureRam {
    pub fn new() -> Option<Self> {
        // SAFETY: the returned non-null handle has a single owner.
        std::ptr::NonNull::new(unsafe { fox_texture_ram_create_v1() }).map(Self)
    }

    pub fn read(&self, key: &[u8; 32], out: &mut [u8], budget: u64) -> bool {
        let Ok(size) = u32::try_from(out.len()) else { return false };
        // SAFETY: valid key and destination buffers borrowed only for the call.
        unsafe { fox_texture_ram_read_v1(self.0.as_ptr(), key.as_ptr(), out.as_mut_ptr(), size, budget) != 0 }
    }

    pub fn write(&self, key: &[u8; 32], input: &[u8], budget: u64) -> bool {
        let Ok(size) = u32::try_from(input.len()) else { return false };
        // SAFETY: the cache copies both borrowed buffers before returning.
        unsafe { fox_texture_ram_write_v1(self.0.as_ptr(), key.as_ptr(), input.as_ptr(), size, budget) != 0 }
    }

    pub fn stats(&self) -> [u64; 6] {
        let mut values = [0; 6];
        // SAFETY: the ABI writes six u64 values.
        unsafe { fox_texture_ram_stats_v1(self.0.as_ptr(), values.as_mut_ptr()) };
        values
    }
}

impl Drop for TextureRam {
    fn drop(&mut self) {
        // SAFETY: the handle's unique owner drops it after all borrows end.
        unsafe { fox_texture_ram_destroy_v1(self.0.as_ptr()) };
    }
}

#[link(name = "fox_bc7_entropy", kind = "raw-dylib")]
unsafe extern "C" {
    fn fox_texture_ram_create_v1() -> *mut std::ffi::c_void;
    fn fox_texture_ram_destroy_v1(cache: *mut std::ffi::c_void);
    fn fox_texture_ram_read_v1(cache: *mut std::ffi::c_void, key: *const u8,
        out: *mut u8, size: u32, budget: u64) -> i32;
    fn fox_texture_ram_write_v1(cache: *mut std::ffi::c_void, key: *const u8,
        input: *const u8, size: u32, budget: u64) -> i32;
    fn fox_texture_ram_stats_v1(cache: *mut std::ffi::c_void, out: *mut u64);
}

pub struct DetilePlan(std::ptr::NonNull<std::ffi::c_void>);

// SAFETY: creation takes copies. The native plan is immutable during execution
// and the Rust borrows keep it alive for the duration of every call.
unsafe impl Send for DetilePlan {}
// SAFETY: each execution borrows its own destination mutably.
unsafe impl Sync for DetilePlan {}

impl DetilePlan {
    pub fn requested() -> bool {
        static ENABLED: OnceLock<bool> = OnceLock::new();
        *ENABLED.get_or_init(|| {
            std::env::var("VICTORY_NATIVE_DETILE").is_ok_and(|v| v.eq_ignore_ascii_case("TILL"))
        })
    }

    pub fn new(rows: &[u64], runs: &[[u64; 2]], pitch: usize) -> Option<Self> {
        let rows_count = u32::try_from(rows.len()).ok()?;
        let runs_count = u32::try_from(runs.len()).ok()?;
        // SAFETY: the native constructor copies the arrays using these lengths.
        std::ptr::NonNull::new(unsafe {
            fox_detile_create_v1(rows.as_ptr(), rows_count, runs.as_ptr().cast(), runs_count, pitch as u64)
        }).map(Self)
    }

    pub fn execute(&self, source: &[u8], destination: &mut [u8]) -> bool {
        // SAFETY: both buffers are disjoint and the plan lives through the call.
        unsafe {
            fox_detile_execute_v1(
                self.0.as_ptr(), source.as_ptr(), source.len() as u64,
                destination.as_mut_ptr(), destination.len() as u64,
            ) == 0
        }
    }
}

impl Drop for DetilePlan {
    fn drop(&mut self) {
        // SAFETY: this is the unique owner and no execution can still borrow it.
        unsafe { fox_detile_destroy_v1(self.0.as_ptr()) }
    }
}

#[link(name = "fox_bc7_entropy", kind = "raw-dylib")]
unsafe extern "C" {
    fn fox_detile_create_v1(rows: *const u64, row_count: u32, runs: *const u64,
        run_count: u32, pitch: u64) -> *mut std::ffi::c_void;
    fn fox_detile_execute_v1(plan: *const std::ffi::c_void, source: *const u8,
        source_len: u64, destination: *mut u8, destination_len: u64) -> i32;
    fn fox_detile_destroy_v1(plan: *mut std::ffi::c_void);
}

pub fn requested() -> bool {
    static ENABLED: OnceLock<bool> = OnceLock::new();
    *ENABLED.get_or_init(|| {
        std::env::var("VICTORY_HYBRID_PRELOAD").is_ok_and(|v| v.eq_ignore_ascii_case("TILL"))
    })
}

pub fn upload_limit(depth: u32, pressure: bool, room: bool, urgent: bool) -> u64 {
    // SAFETY: the C ABI takes four integers by value and returns a byte limit.
    unsafe { fox_preload_limit(depth, pressure.into(), room.into(), urgent.into()) }
}

pub fn workers() -> u32 {
    let processors = std::thread::available_parallelism().map_or(1, |n| n.get() as u32);
    let requested = std::env::var("VICTORY_PRELOAD_WORKERS")
        .ok()
        .and_then(|n| n.parse().ok())
        .unwrap_or(0);
    // SAFETY: this policy takes two integers by value.
    unsafe { fox_preload_workers(processors, requested) }
}

pub fn charge(source: u64, staging: u64) -> u64 {
    // SAFETY: this policy takes two integers by value.
    unsafe { fox_preload_charge(source, staging) }
}

#[link(name = "fox_bc7_entropy", kind = "raw-dylib")]
unsafe extern "C" {
    fn fox_preload_limit(depth: u32, pressure: u32, room: u32, urgent: u32) -> u64;
    fn fox_preload_workers(processors: u32, requested: u32) -> u32;
    fn fox_preload_charge(source: u64, staging: u64) -> u64;
}

#[cfg(windows)]
pub fn cache_read(
    path: &[u16],
    key: &[u8; 32],
    checksum: &mut [u8; 32],
    output: &mut [u8],
) -> bool {
    let Ok(size) = u32::try_from(output.len()) else {
        return false;
    };
    // SAFETY: all buffers are disjoint and live for the call. The path terminator
    // bounds the native read, and the output extent is supplied explicitly.
    path.last() == Some(&0)
        && unsafe {
            fox_preload_cache_read(
                path.as_ptr(),
                key.as_ptr(),
                checksum.as_mut_ptr(),
                output.as_mut_ptr(),
                size,
            ) != 0
        }
}

#[cfg(windows)]
pub fn cache_write(path: &[u16], key: &[u8; 32], checksum: &[u8; 32], data: &[u8]) -> bool {
    let Ok(size) = u32::try_from(data.len()) else {
        return false;
    };
    // SAFETY: the terminated path and all slices are borrowed only until the
    // native function has made its own copies.
    path.last() == Some(&0)
        && unsafe {
            fox_preload_cache_write(
                path.as_ptr(),
                key.as_ptr(),
                checksum.as_ptr(),
                data.as_ptr(),
                size,
            ) != 0
        }
}

#[link(name = "fox_bc7_entropy", kind = "raw-dylib")]
unsafe extern "C" {
    fn fox_preload_cache_read(
        path: *const u16,
        key: *const u8,
        checksum: *mut u8,
        output: *mut u8,
        size: u32,
    ) -> i32;
    fn fox_preload_cache_write(
        path: *const u16,
        key: *const u8,
        checksum: *const u8,
        data: *const u8,
        size: u32,
    ) -> i32;
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn native_policy_reserves_capacity_and_urgent_headroom() {
        const MIB: u64 = 1 << 20;
        // SAFETY: the native policy accepts any two u32 values.
        unsafe {
            assert_eq!(fox_preload_workers(16, 0), 8);
            assert_eq!(fox_preload_workers(16, 4), 4);
            assert_eq!(fox_preload_workers(8, 32), 6);
            assert_eq!(fox_preload_workers(2, 0), 1);
        }
        assert_eq!(charge(1, 1), 256 << 10);
        assert_eq!(charge(MIB, 2 * MIB), 3 * MIB);
        assert_eq!(charge(u64::MAX, 1), u64::MAX);
        assert_eq!(upload_limit(0, false, true, false), 80 * MIB);
        assert_eq!(upload_limit(0, false, true, true), 96 * MIB);
        assert_eq!(upload_limit(64, false, true, false), 24 * MIB);
        assert_eq!(upload_limit(64, false, true, true), 48 * MIB);
        assert_eq!(upload_limit(0, true, true, false), 0);
        assert_eq!(upload_limit(0, false, false, true), 16 * MIB);
    }
}
