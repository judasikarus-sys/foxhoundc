use std::sync::OnceLock;

use std::{
    os::windows::ffi::OsStrExt,
    path::PathBuf,
    sync::atomic::{AtomicU64, Ordering::Relaxed},
};

static HITS: AtomicU64 = AtomicU64::new(0);
static MISSES: AtomicU64 = AtomicU64::new(0);
static INVALID: AtomicU64 = AtomicU64::new(0);
static WRITE_REFUSED: AtomicU64 = AtomicU64::new(0);
static RAM: OnceLock<Option<(victory_formats::preload::TextureRam, u64)>> = OnceLock::new();
static READY_US: AtomicU64 = AtomicU64::new(0);
static READY_COUNT: AtomicU64 = AtomicU64::new(0);
static READY_MAX_US: AtomicU64 = AtomicU64::new(0);
static EFFECTIVE_BUDGET: AtomicU64 = AtomicU64::new(0);

fn ram() -> Option<&'static (victory_formats::preload::TextureRam, u64)> {
    RAM.get_or_init(|| {
        let enabled = std::env::var("VICTORY_RAM_OFFLOAD").is_ok_and(|v| v.eq_ignore_ascii_case("TILL"));
        if !enabled {
            return None;
        }
        let gib = std::env::var("VICTORY_RAM_CACHE_GB").ok()
            .and_then(|value| value.parse::<u64>().ok()).unwrap_or(16).min(16);
        Some((victory_formats::preload::TextureRam::new()?, gib << 30))
    }).as_ref()
}

pub(super) fn ram_enabled() -> bool {
    ram().is_some()
}

pub(super) fn note_ready(start: std::time::Instant) {
    let us = start.elapsed().as_micros() as u64;
    READY_US.fetch_add(us, Relaxed);
    READY_COUNT.fetch_add(1, Relaxed);
    READY_MAX_US.fetch_max(us, Relaxed);
}

pub(super) fn decode_ram<E>(
    cache: &victory_formats::preload::TextureRam,
    source: &[u8],
    out: &mut [u8],
    budget: impl Fn() -> u64,
    decode: impl FnOnce(&mut [u8]) -> Result<(), E>,
) -> Result<(), E> {
    if !(16..=2 << 20).contains(&out.len()) || !out.len().is_multiple_of(16) {
        return decode(out);
    }
    let room = budget();
    EFFECTIVE_BUDGET.store(room, Relaxed);
    let mut hash = blake3::Hasher::new();
    // In-process only. DirectStorage uses one immutable set of BC7 tables.
    // Hash the compressed bytes again on each request; changes produce a
    // different identity even if the guest reuses its resource address.
    hash.update(b"foxhound-decoded-bc7-ram-v1");
    hash.update(&[u8::from(victory_formats::bcpack::bc7_native_enabled())]);
    hash.update(&(out.len() as u32).to_le_bytes());
    hash.update(source);
    let key = hash.finalize();
    if cache.read(key.as_bytes(), out, room) {
        return Ok(());
    }
    decode(out)?;
    cache.write(key.as_bytes(), out, budget());
    Ok(())
}

#[cfg(test)]
pub(super) fn ram_hits() -> u64 {
    ram().map_or(0, |(cache, _)| cache.stats()[2])
}

pub(super) fn log() {
    if victory_gpu::texture_ram_stats_enabled() {
        let (configured, [charged, entries, hits, misses, evictions, refusals]) =
            RAM.get().and_then(Option::as_ref).map_or((0, [0; 6]), |(cache, cap)| (*cap, cache.stats()));
        tracing::info!(configured_bytes = configured, effective_bytes = EFFECTIVE_BUDGET.load(Relaxed),
            charged_bytes = charged, entries, hits, misses, evictions, refusals,
            bc7_requests = READY_COUNT.load(Relaxed), bc7_ready_us = READY_US.load(Relaxed),
            bc7_ready_max_us = READY_MAX_US.load(Relaxed), "texture RAM cache totals");
    }
    if root().is_some() {
        tracing::info!(
            hits = HITS.load(Relaxed),
            misses = MISSES.load(Relaxed),
            checksum_failures = INVALID.load(Relaxed),
            write_refused = WRITE_REFUSED.load(Relaxed),
            "hybrid preload BC7 cache totals"
        );
    }
}

#[cfg(test)]
fn root() -> Option<&'static PathBuf> {
    // DirectStorage tests use synthetic tables and must leave user caches alone.
    None
}

#[cfg(not(test))]
fn root() -> Option<&'static PathBuf> {
    static ROOT: OnceLock<Option<PathBuf>> = OnceLock::new();
    ROOT.get_or_init(|| {
        if !victory_formats::preload::enabled()
            || !std::env::var("VICTORY_PRELOAD_CACHE").is_ok_and(|v| v.eq_ignore_ascii_case("TILL"))
        {
            return None;
        }
        victory_core::Config::load()
            .and_then(|config| config.cache_subdir("bc7-preload-v1"))
            .ok()
    })
    .as_ref()
}

pub(super) fn decode<E>(
    source: &[u8],
    out: &mut [u8],
    file_source: bool,
    in_flight: impl Fn() -> u64,
    decode: impl FnOnce(&mut [u8]) -> Result<(), E>,
) -> Result<(), E> {
    if file_source && let Some((cache, budget)) = ram() {
        return decode_ram(cache, source, out, || victory_gpu::texture_ram_budget(*budget, in_flight()), decode);
    }
    let Some(root) =
        root().filter(|_| (16..=256 * 1024).contains(&out.len()) && out.len().is_multiple_of(16))
    else {
        return decode(out);
    };
    decode_at(root, source, out, decode)
}

fn decode_at<E>(
    root: &std::path::Path,
    source: &[u8],
    out: &mut [u8],
    decode: impl FnOnce(&mut [u8]) -> Result<(), E>,
) -> Result<(), E> {
    // The version covers the format, the built-in tables and both decoders.
    // Keep Rust-control and native-requested runs in distinct key spaces.
    let mut hasher = blake3::Hasher::new();
    hasher.update(b"foxhound-bc7-preload-v1");
    hasher.update(&[u8::from(victory_formats::bcpack::bc7_native_enabled())]);
    hasher.update(&(out.len() as u32).to_le_bytes());
    hasher.update(source);
    let key = hasher.finalize();
    let slot = u16::from_le_bytes([key.as_bytes()[0], key.as_bytes()[1]]) & 1023;
    let path = root.join(format!("{slot:04x}.bin"));
    let path: Vec<u16> = path.as_os_str().encode_wide().chain([0]).collect();
    let mut checksum = [0; 32];
    if victory_formats::preload::cache_read(&path, key.as_bytes(), &mut checksum, out) {
        if blake3::hash(out).as_bytes() == &checksum {
            HITS.fetch_add(1, Relaxed);
            return Ok(());
        }
        INVALID.fetch_add(1, Relaxed);
    }
    MISSES.fetch_add(1, Relaxed);
    decode(out)?;
    if !victory_formats::preload::cache_write(
        &path,
        key.as_bytes(),
        blake3::hash(out).as_bytes(),
        out,
    ) {
        WRITE_REFUSED.fetch_add(1, Relaxed);
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn ram_cache_reclaims_budget_and_prevents_duplicate_resident_entries() {
        let cache = victory_formats::preload::TextureRam::new().unwrap();
        let mut out = [0; 16];
        let key = [1; 32];
        assert!(!cache.write(&key, &[3; 16], 271));
        std::thread::scope(|scope| {
            for _ in 0..8 {
                scope.spawn(|| assert!(cache.write(&key, &[3; 16], 272)));
            }
        });
        assert_eq!(cache.stats()[..2], [272, 1]);
        assert!(cache.read(&key, &mut out, 272));
        assert_eq!(out, [3; 16]);
        assert!(!cache.read(&[2; 32], &mut out, 272));
        assert!(cache.write(&[2; 32], &[4; 16], 272));
        assert!(!cache.read(&key, &mut out, 272));
        assert!(!cache.read(&[2; 32], &mut out, 0));
        assert_eq!(cache.stats()[..2], [0, 0]);
        assert_eq!(cache.stats()[4], 2);
    }

    #[test]
    fn cache_reads_after_async_publish_and_redecodes_corruption() {
        let cache = tempfile::tempdir().unwrap();
        let root = cache.path();
        let source = b"synthetic";
        let mut output = [0; 16];
        decode_at(root, source, &mut output, |out| {
            out.fill(43);
            Ok::<_, ()>(())
        })
        .unwrap();

        let deadline = std::time::Instant::now() + std::time::Duration::from_secs(5);
        let file = loop {
            if let Some(file) = std::fs::read_dir(root)
                .unwrap()
                .flatten()
                .map(|entry| entry.path())
                .find(|path| path.extension().is_some_and(|ext| ext == "bin"))
            {
                break file;
            }
            assert!(
                std::time::Instant::now() < deadline,
                "cache writer did not publish"
            );
            std::thread::sleep(std::time::Duration::from_millis(10));
        };

        output.fill(0);
        decode_at(root, source, &mut output, |_| Err(())).unwrap();
        assert_eq!(output, [43; 16]);

        let mut entry = std::fs::read(&file).unwrap();
        *entry.last_mut().unwrap() ^= 1;
        std::fs::write(&file, entry).unwrap();
        assert_eq!(decode_at(root, source, &mut output, |_| Err(())), Err(()));
    }
}
