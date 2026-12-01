//! Offline scheduling around the existing shader cache format.

use std::collections::HashSet;
use std::sync::Mutex;
use std::sync::mpsc::{SyncSender, sync_channel};
use std::time::Instant;
use victory_pipeline::CacheKey;

use super::{CACHE, Cache, HostShader, Ordering, build, decode, encode};
use std::sync::atomic::AtomicU64;

#[derive(Default)]
struct Times([AtomicU64; 5]);

impl Times {
    fn measure<T>(&self, slot: usize, f: impl FnOnce() -> T) -> T {
        let start = Instant::now();
        let result = f();
        self.0[slot].fetch_add(start.elapsed().as_nanos() as u64, Ordering::Relaxed);
        result
    }
}

pub enum Outcome {
    Duplicate,
    Hit,
    Translated,
}

/// Small batches can use the fast class. Larger batches leave both classes
/// available and share work dynamically under the OS scheduler.
pub fn prefer_fast_cores(workers: usize) {
    use windows_sys::Win32::System::Threading::{GetCurrentThread, SetThreadSelectedCpuSets};
    static FAST: std::sync::OnceLock<Vec<u32>> = std::sync::OnceLock::new();
    let fast = FAST.get_or_init(|| crate::cores::fast_of(&crate::cores::cpu_sets()));
    if workers <= fast.len() && !fast.is_empty() {
        // SAFETY: current thread and CPU set IDs returned by the OS.
        unsafe { SetThreadSelectedCpuSets(GetCurrentThread(), fast.as_ptr(), fast.len() as u32) };
    }
}

pub struct Session<'a> {
    cache: &'a Cache,
    build: [u8; 32],
    seen: [Mutex<HashSet<CacheKey>>; 32],
    writes: Vec<SyncSender<(CacheKey, Vec<u8>)>>,
    times: &'a Times,
}

impl Session<'_> {
    pub fn prepare(&self, container: &[u8]) -> Result<Outcome, String> {
        self.prepare_with(
            container,
            |bytes| victory_shader::emit::translate(bytes).map_err(|e| e.to_string()),
            |shader| crate::pipeline::samplers::know(&shader.static_samplers),
        )
    }

    fn prepare_with(
        &self,
        container: &[u8],
        translate: impl FnOnce(&[u8]) -> Result<HostShader, String>,
        samplers: impl FnOnce(&HostShader),
    ) -> Result<Outcome, String> {
        let key = self.times.measure(0, || {
            CacheKey::from_parts("shader.dxil", 1, &[&self.build, container])
        });
        let shard = &self.seen[usize::from(key.shard_byte()) % self.seen.len()];
        if !shard.lock().unwrap_or_else(|e| e.into_inner()).insert(key) {
            return Ok(Outcome::Duplicate);
        }
        let cached = self.times.measure(1, || {
            std::fs::read(self.cache.path_for(&key))
                .ok()
                .and_then(|b| decode(&b))
        });
        if let Some(shader) = cached {
            samplers(&shader);
            return Ok(Outcome::Hit);
        }
        let shader = self.times.measure(2, || translate(container))?;
        let bytes = self.times.measure(3, || encode(&shader));
        self.writes[usize::from(key.shard_byte()) % self.writes.len()]
            .send((key, bytes))
            .map_err(|_| "shader cache writer stopped".to_owned())?;
        samplers(&shader);
        Ok(Outcome::Translated)
    }
}

/// The device and cache key settings are established once before workers run.
pub fn run(workers: usize, work: impl FnOnce(&Session<'_>)) -> Result<[f64; 5], String> {
    let _ = crate::host::host();
    run_with(
        CACHE.get().ok_or("shader cache unavailable")?,
        build(),
        workers,
        work,
    )
}

fn run_with(
    cache: &Cache,
    build: [u8; 32],
    workers: usize,
    work: impl FnOnce(&Session<'_>),
) -> Result<[f64; 5], String> {
    let times = Times::default();
    let failed = std::thread::scope(|scope| {
        let timing = &times;
        let count = (workers / 2).clamp(1, 4);
        let mut writers = Vec::with_capacity(count);
        let mut writes = Vec::with_capacity(count);
        for _ in 0..count {
            let (sender, receiver) = sync_channel::<(CacheKey, Vec<u8>)>(8);
            writes.push(sender);
            writers.push(scope.spawn(move || {
                let mut failed = None;
                while let Ok(first) = receiver.recv() {
                    for (key, bytes) in std::iter::once(first).chain(receiver.try_iter().take(7)) {
                        if let Err(error) = timing.measure(4, || cache.publish(&key, &bytes)) {
                            failed
                                .get_or_insert_with(|| format!("writing shader cache: {error:#}"));
                        }
                    }
                }
                failed
            }));
        }
        let session = Session {
            cache,
            build,
            seen: std::array::from_fn(|_| Mutex::default()),
            writes,
            times: &times,
        };
        work(&session);
        drop(session);
        let mut failed = None;
        for writer in writers {
            let error = writer.join().expect("shader writer panicked");
            failed = failed.or(error);
        }
        failed
    });
    if let Some(error) = failed {
        return Err(error);
    }
    Ok(times.0.map(|n| n.into_inner() as f64 / 1e6))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn shutdown_drains_pending_writes_after_publication_failure() {
        let dir = tempfile::tempdir().unwrap();
        let cache = Cache::open(dir.path()).unwrap();
        let build = [23; 32];
        let key = |input: &[u8]| CacheKey::from_parts("shader.dxil", 1, &[&build, input]);
        let blocked = cache.path_for(&key(b"blocked"));
        std::fs::create_dir_all(&blocked).unwrap();
        let shader = victory_shader::emit::host::stub_ps();
        let result = run_with(&cache, build, 8, |session| {
            session
                .prepare_with(b"blocked", |_| Ok(shader.clone()), |_| {})
                .unwrap();
            for i in 0..64u32 {
                session
                    .prepare_with(&i.to_le_bytes(), |_| Ok(shader.clone()), |_| {})
                    .unwrap();
            }
        });
        assert!(result.unwrap_err().contains("writing shader cache"));
        assert!(blocked.is_dir());
        for i in 0..64u32 {
            let bytes = std::fs::read(cache.path_for(&key(&i.to_le_bytes()))).unwrap();
            assert_eq!(decode(&bytes), Some(shader.clone()));
        }
    }

    #[test]
    fn offline_and_runtime_share_cache_keys_and_atomic_entries() {
        let dir = tempfile::tempdir().unwrap();
        let cache = Cache::open(dir.path()).unwrap();
        let build = [17; 32];
        let shader = victory_shader::emit::host::stub_ps;
        assert_eq!(
            super::super::cached(&cache, &build, b"old", |_| Ok(shader())),
            Ok(shader())
        );
        run_with(&cache, build, 4, |session| {
            assert!(matches!(
                session
                    .prepare_with(b"old", |_| panic!("old key missed"), |_| {})
                    .unwrap(),
                Outcome::Hit
            ));
            assert!(matches!(
                session
                    .prepare_with(b"new", |_| Ok(shader()), |_| {})
                    .unwrap(),
                Outcome::Translated
            ));
            assert!(matches!(
                session
                    .prepare_with(b"new", |_| panic!("duplicate"), |_| {})
                    .unwrap(),
                Outcome::Duplicate
            ));
        })
        .unwrap();
        assert_eq!(
            super::super::cached(&cache, &build, b"new", |_| panic!("offline entry missed")),
            Ok(shader())
        );

        let key = CacheKey::from_parts("shader.dxil", 1, &[&build, b"old"]);
        std::fs::write(cache.path_for(&key), b"VSH1 broken").unwrap();
        run_with(&cache, build, 1, |session| {
            assert!(matches!(
                session
                    .prepare_with(b"old", |_| Ok(shader()), |_| {})
                    .unwrap(),
                Outcome::Translated
            ));
        })
        .unwrap();
        assert_eq!(
            super::super::cached(&cache, &build, b"old", |_| panic!("repair missed")),
            Ok(shader())
        );
    }
}
