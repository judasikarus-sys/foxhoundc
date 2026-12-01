# Offline shader translation and cache performance

## Hot path audit

The offline commands already translated independent programs in parallel. They did so one file at a time, creating worker threads and, for diagnostic translation, validator and D3D12 contexts per file. Raw DXBC records were passed as the complete file suffix. This made hashing depend on unrelated trailing bytes and prevented identical raw containers at different offsets from deduplicating. The disk cache concatenated the build fingerprint and container for hashing, then immediately reopened and decoded the entry after a cold write.

The offline commands now process bounded file batches and reuse worker-local contexts across each batch. The cache command schedules larger raw containers first, claims jobs dynamically, and prefers the faster Windows CPU-set class when the batch fits on it. Larger worker groups can use both core classes. Raw inputs are bounded by the validated container length. The cache command hashes the existing key in parts, deduplicates by the full key, and queues encoded misses to up to four bounded background writers. Writers drain ready entries in small batches and publish each file atomically. Warm entries still pass cache decoding and validation.

Rust remains responsible for the parser, IR, transforms and emission. Diagnostic translation times those stages plus D3D12 pipeline creation. Cache precompilation emits DXIL directly and does not compile driver pipelines. Its separate totals cover key hashing, cache read/decode, translation, encoding and publication. The profiling numbers are sums across workers, so they can exceed elapsed wall time. No native SIMD replacement was justified by the measured hashing cost.

The translator fingerprint, converter version and VSH1 payload are unchanged. Offline-only code is outside the fingerprint. Existing correctly keyed entries remain readable by both paths, and old suffix-keyed files remain on disk. Changes to shader semantics or encoding still use the existing version or fingerprint invalidation.

## Windows standalone results

The fixture contained 2,048 unique synthetic DXBC compute containers and 256 repeated records across 128 files. No game shader was used. The machines' normal OS file caching remained enabled. Each worker count used a fresh cold directory outside the repository and a separate warm copy. Times are in-process wall seconds and include cache publication.

| Translation workers | Cold | Warm |
| ---: | ---: | ---: |
| 1 | 2.13 | 1.14 |
| 4 | 1.45 | 0.51 |
| 8 | 1.05 | 0.42 |
| 12 | 1.89 | 0.39 |
| 16 | 1.05 | 0.38 |
| 20 | 1.07 | 0.39 |
| 28 | 1.13 | 0.36 |

The initial bounded single-writer implementation took 2.17 s cold at eight translation workers, compared with 1.05 s with four background writers. At eight workers, aggregate cold stages took 3.2 ms for hashing, 182.4 ms for cache reads or misses, 516.0 ms for translation, 5.4 ms for encoding, and 3,006.3 ms for overlapping writes. Warm translation and writes both measured zero. The 12-worker cold run showed substantial filesystem variance.

A separate eight-worker A/B used the prior local executable and the current debug executable, alternated their order, and measured process wall time on identical inputs. Each executable ran against a fresh cache, then immediately against its own warm cache. Across two samples, cold time dropped from 1.279–1.312 s to 1.074–1.110 s and warm time from 0.433–0.439 s to 0.354–0.359 s. The prior executable counted 2,304 suffix-keyed records. The current executable writes 2,048 actual containers and skips 256 duplicates.

The diagnostic command deduplicated the input down to 96 distinct programs and created 96 standalone D3D12 pipelines. Its aggregate times were 1.5 ms parsing, 10.8 ms IR construction, 4.7 ms transforms, 17.2 ms DXIL emission, 16,355.2 ms driver pipeline creation and 1.9 ms hashing. This minimal compute corpus measures scheduling and cache behavior. The reported gameplay-material baseline of 1,000 shaders in 13 seconds uses a different workload.

Cache keys and payloads matched byte for byte at every worker count. The raw source, bidirectional cache compatibility, corrupt entry repair, pipeline cache, and targeted native parser, IR, structure, resource and spill tests passed. Standalone D3D12 pipeline creation passed on the fixture. The full shader suite did not pass on this host. The installed Windows SDK validator rejects Shader Model 6.6, and the full test process also terminated with an access violation. In-game rendering was not tested.

## Access violation investigation

The clean `7b25b72` baseline and the current full `victory-shader` test executables both terminate with `0xc0000005`. Running just `emit::atomic_tests::heap_texture_atomic_widths` reproduces the same instruction on both. GDB stopped at RVA `0xC9C89` in the Windows SDK 19041 x64 `dxil.dll`, file version `10.0.19041.685`. The bytes `80 38 00` decode to `cmp byte ptr [rax], 0` with `rax = 0`. Matching Rust PDB symbols resolve the first executable frames to `Validator::validate` at `validator.rs:183` and the atomic-texture test at `emit/mod.rs:2974`. Private symbols for the DLL were unavailable.

The atomic-texture test passed when the validator was unavailable and its validation block was bypassed. The separate constant-color test receives an ordinary validator error for `ps_6_6`. Both involve the same SDK DLL, but the evidence does not establish that the unsupported profile caused the null read. The standalone test executable does not run the offline cache writer or create a D3D12 context in the faulting test. The separate `victory.exe` incident still needs its own dump and matching symbols.

Each diagnostic worker creates, uses, and drops its own validator and D3D12 host context. Only plain emitted shader data is shared for pairing. The validator releases its COM instance when the worker exits. The current loader retains the DLL reference until process exit, so repeated loads merit separate lifetime cleanup. The cache writers receive owned encoded bytes, and the coordinator closes their senders and explicitly joins every writer. A regression test forces one publication to fail and checks that all 64 other queued entries are readable when the coordinator returns.
