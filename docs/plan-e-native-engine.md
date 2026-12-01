# Plan E native engine audit

The RTX 4070 log recorded a 5.16 s interval with 4.80 s of estimated queue idle time. The separate 28% worst-hitch comparison used different rendering and cache conditions. A historical RX 7900 XTX trace attributed 10 ms of a 55 ms frame to host-copy refresh within 48 ms of submission preparation. These identify a critical path, with no isolated detile share in the captured data. See [experimental comparison](experimental-vs-foxhound-performance.md) and [host submission findings](findings.md).

| Rank and source | Existing cost and dependencies | Replacement and expected benefit | Complexity, risk, and validation |
| --- | --- | --- | --- |
| 1. Texture refresh and detile, GPU `texture.rs` and formats `texture.rs` | Memory pinning, write watch, hashing, swizzle walking and D3D12 footprints. The walker allocates runs on every call and checks each copied range. No isolated production timing. | C++20 immutable copy plans and batched row copying on caller-owned memory. Reuse plans over repeated refreshes. | Medium. Preserve pitch, mip tails, arrays, padding and partial mapping. Compare full output against Rust, measure plan setup and recurring work, then use GPU readback. |
| 2. Host buffer refresh and submit, GPU `host.rs`, `shadow.rs`, and `queue/behind.rs` | Worker refresh, dirty range tracking, mapped reads, resource barriers and command list ordering. Historical host refresh cost above applies to the entire path. | C/C++ coalesced copy batches after memory provenance is resolved. Reduce submission-thread copy preparation if range tracing confirms it. | High. Ordering and guest/GPU write visibility can regress. Replay and compare dirty pages and submission timing before migrating. |
| 3. Staging and lifetime, GPU `pool.rs`, `resource.rs`, `texture/ahead.rs` | Pooled D3D12 upload heaps; Plan C already reserves bytes and holds staging through a copy fence. No isolated allocator cost. | C++ allocator or fence retirement batches only if measured. Reuse the pool and the command queue during this slice. | High. Budget pressure, aliasing and early reuse are key hazards. Test fences, stale generations, pressure and fallback. |
| 4. Background scheduling and DirectStorage, HLE `dstorage.rs` | Priority lanes, admission, positional reads, zlib and BCPack, ordered status markers. Existing CPU decode and destination telemetry. | Keep guest queue semantics in Rust. Consider C++ batches for read/decode preparation after IO and wait attribution. | High. Test closure, errors, status ordering and physical-page destinations. |
| 5. Binary decoding, formats `bcpack.rs`, native `bc7_*.cpp` and `memory.c` | Native BC7 already has a C ABI and FRAN fallback. Live comparison sampled 1,024 requests without a mismatch. | Keep BC7 selection independent. Profile rANS and history dependencies before investigating GPU or further assembly. | High for new kernels. Require byte-exact replay, malformed inputs and CPU dispatch coverage. |
| 6. Resource and pipeline caches, HLE `dstorage_preload_cache.rs`, native `preload_cache.cpp`, GPU `shader_cache.rs` | Bounded BC7 disk cache and separate shader cache. End-to-end hit benefit and NVMe throughput are unmeasured for Plan E. | Extend native cache batching only after isolated traces. Keep guest keys, existing formats and enablement. | Medium. Validate versioning, eviction, corrupt files, atomic publish and warm/cold throughput in a disposable directory. |
| 7. Numerical work and statistics, native `cache_analytics.f90`, `resources.cpp`, `resource_admin.asm`, GPU `host.rs` | Existing ISO_C_BINDING endpoint experiment, C++ AVX2 comparison, assembly counters and Rust interval statistics. No evidence that frame analysis is a submission bottleneck. | Fortran advisory scoring and offline statistics once traces provide inputs. Leave admission and lifetime decisions with their owners. | Low offline, higher when connected to scheduling. Compare C++ and Fortran equivalence and cost. |
| 8. Configuration and diagnostics, `launcher/Launcher.cs`, experimental PowerShell launcher and Pascal archive | Existing WinForms launcher reads an INI and supports extra environment switches. Archived Pascal covers standalone stats. | Extend existing C# UI after switches stabilize. Keep optional Pascal analysis outside the runtime. | Low to medium. Validate old INI files and builds without experimental compilers. |

The translation, executable loader, HLE semantics and guest state remain Rust. GPU transformation and compressed-format compute experiments need a separate dependency and barrier audit. The first migration gates native detile independently of BC7 and Plan C preload selection.

## First migration

Rust computes console layout offsets using the same run builder as the reference path. C++ owns an immutable plan that copies one whole subresource into caller-owned D3D12 staging. Each staging allocation caches its plans, with a 64 MiB process-wide metadata cap. The `fox_detile_create_v1`, `fox_detile_execute_v1` and `fox_detile_destroy_v1` functions use opaque handles, fixed-width lengths, and explicit failure results. Plan creation copies its descriptors and catches allocation exceptions. Execution borrows disjoint buffers and checks their last accessed bytes before writing. Rust owns the handle and keeps the staging buffer, COM objects, resource identity and fences under their existing owners.

Launchers default to FRAN. Request `-NativeDetile TILL` in the experimental PowerShell launcher or select **Texture detile** in the C# launcher. Direct runs can set `VICTORY_NATIVE_DETILE=TILL` with a `hybrid-preload` build. Retain BC7 FRAN for the comparison. Unsupported layouts, D3D12 on-demand staging, native budget refusals and failed length checks use the Rust path. Cached plans have an upfront cost, so single-use uploads may lose time.

The optional Plan D kernel applies an exponential moving estimate to contiguous arrays of per-resource observations. The C++ and ISO_C_BINDING Fortran kernels run independently in the numerical harness. The estimate does not control admission, priority or eviction during this slice.

## Build and validate

Use these workspace-relative output directories for experimental checks.

| Output | Directory |
| --- | --- |
| Hybrid preload validation | `target/hybrid-validation` |
| Native backend validation | `target/native-validation` |
| Native benchmark binaries and results | `target/native-benchmarks` |
| Launcher validation | `target/launcher-validation` |
| Package validation | `target/package-validation` |

Pass the appropriate directory to Cargo with `--target-dir`. The release bundle is built at `target/foxhound-experimental`.

- The existing experimental build links the native detile ABI into `fox_bc7_entropy.dll` with MSYS2 UCRT64 GCC 16.2.0, C17 for the existing C ABI and C++20 for the preload engine. The packaging script uses `-O2` for the runtime DLL. The standalone release benchmark used native `-O3` and Rust 1.98.1's release profile. No global AVX2 requirement was introduced.
- Pass `-CheckNumerics` to the experimental build script to build and run the optional C++/Fortran comparator with GNU Fortran 16.2.0, Fortran 2018 and `-O3`. The Rust fallback build requires neither that compiler nor the runtime DLL.
- Build the existing launcher with `scripts/build-launcher.ps1` and the .NET Framework 4 C# compiler. Build the read-only frame log tool with `fpc -O2 -FE<output-directory> scripts/frame-log.pas` using Free Pascal 3.2.2. It counts present windows and stalls over 50 ms and 100 ms, and reports the longest interval without combining per-window quantiles.
- With the experimental DLL on PATH, run `cargo test --release -p victory-formats --features hybrid-preload --lib texture::tests`. Run the microbenchmark with `cargo test --release -p victory-formats --features hybrid-preload --lib native_detile_benchmark -- --ignored --nocapture`. Windows 10's standalone D3D12 test executable needs the matching Agility SDK exports and side-by-side runtime to exercise shader model 6.6.

## Standalone results

| Check | Result |
| --- | --- |
| Texture layout tests | 20 passed, including full-buffer byte parity across linear, 4 KiB and 64 KiB swizzles, padded rows, array slices and mip tails. |
| D3D12 upload-ahead tests | Three passed with each detile backend. The TILL run verified cached plan creation and BC7 texture GPU readback against Rust with BC7 FRAN. |
| DirectStorage tests | 20 passed with BC7 FRAN and the cache switch off. The independent cache test uses disposable files. One benchmark was ignored. |
| Synthetic 8 MiB textured copy, final run | Rust 448.6 µs, cached native 447.6 µs, one plan build 22.7 µs. An earlier run measured 475.7 µs, 465.0 µs and 31.5 µs respectively. This is close to parity across runs. |
| Four-byte ABI probe | About 4 ns per native call including buffer checks and the copy. The direct Rust copy was below the benchmark's integer-nanosecond resolution. |
| C++/Fortran moving estimate | Exact agreement on the harness data. Both measured 0.138 ms per million estimates. |
| Frame log tool | Synthetic fixture returned nine frames in two windows, three above 50 ms, two above 100 ms, a 5,160 ms maximum and one malformed window. |

## Files by responsibility

- Native detile ABI and engine: `crates/experimental-memory/native/preload.h`, `preload.cpp` and `crates/experimental-memory/src/preload.rs`.
- Layout parity, benchmark and D3D12 staging integration: `crates/victory-formats/src/texture.rs`, `crates/victory-gpu/src/texture.rs` and `texture/ahead.rs`, and the GPU and HLE Cargo feature wiring.
- Advisory numerical routines and harness: `crates/experimental-memory/native/cache_analytics.h`, `cache_analytics.f90`, `resources.cpp` and `bc7_check.c`.
- Configuration, build and diagnostics: `launcher/Launcher.cs`, `scripts/launch-foxhound-experimental.ps1`, `scripts/build-foxhound-experimental.ps1` and `scripts/frame-log.pas`.

## Next implementation target

Separate memory pinning, dirty-range collection, copying, and submission-ready delay in the host refresh timeline. Use comparable traces to select a single copy-preparation batch, then test coalesced copies against Rust before moving staging ownership or adding GPU compute. A standalone HLSL detile prototype should start with one independent supported layout and validate barriers, queue residency and byte-exact readback before competing with graphics. Full loading, saturation, CPU/GPU use, RAM/VRAM, NVMe throughput, cache effectiveness and gameplay rendering and frame distributions require a controlled game run.

## Detile tuning and coherency follow-up

- Fixed-width plans use compact 32-bit column offsets and copy four runs per loop. Wide rows with chunks below 32 bytes reuse column loads across two rows. Contiguous linear rows use one bulk copy. GCC dispatches the 32-byte copy to AVX2 on supported CPUs. The portable path and v1 ABI remain available.
- Staging reuses immutable plans from a 256-entry FIFO geometry cache. The native metadata budget remains 64 MiB. Cold construction still costs more than a cache hit. Single-use layouts can miss the shared cache and pay the setup cost.
- The existing pinned fully mapped path already writes directly to mapped upload staging. `VICTORY_TEXTURE_DIRECT_WATCHED=1` also tries it on write-watched memory, under the title-memory read guard, for committed ranges without soft views. Failed eligibility uses the existing scratch and copy. It is independently switchable and off by default.
- Texture write collection reuses bounded thread-local scratch. The existing shadow path already joins adjacent and overlapping dirty ranges. Selective tiled refresh would need a validated mapping from dirty pages to output runs, including aliased pages and mip tails.
- A sparse all-zero read that leaves the prior staging bytes intact also keeps their digest. A changed fingerprint can now trigger a retry when a partial texture has the same number of mapped bytes. The existing recheck warning includes the mapping epoch, sampled mapped bytes, and slot write stamp. Rejected ahead jobs log both staging generations at debug level. Raw descriptor rejection logs alignment and view kind, preserving the existing typed null fallback.
- `VICTORY_TEXTURE_REFRESH_PROFILE=1` separates kernel/source copying and detiling from dirty collection and memory pinning. Graphics submission logs report ready-to-sender delay, and hybrid preload logs report copy-ready delay and their existing starvation proxy. The sender now iterates command-list boundaries without allocating a second vector.

The reported 689 native BC7 requests and zero fallbacks establish backend operation at that checkpoint. The texture-update warning is shared with the Rust and vanilla paths. The fixes cover identified refresh and retry cases. The cause of the reported gameplay artifacts remains unverified.

### Profiling and benchmark method

The standalone release fixture alternates Rust and native execution order, uses identical buffers and layouts, and reports p10/p50/p90 of nine batch means. A second 8 MiB case rotates 16 source and destination pairs to increase cache pressure. The reported GiB/s is output payload throughput. It excludes hidden traffic such as cache fills and writebacks. Cold plan construction and cache lookup are measured separately. The fixed-32 fixture separately exercises the SIMD kernel.

Windows Performance Recorder refused CPU profiling with `0xc5585011` in both execution contexts. Cache-miss counts, retired instructions, branch mispredictions and physical memory bandwidth are therefore unmeasured. Disassembly shows the fixed-width loop reduced branch frequency by grouping four runs and that GCC lowered AVX2 copies to `vmovdqu`. The inline assembly probe gave no repeatable advantage over intrinsics or portable code and was omitted.

### Standalone tuning results

Times below are p10 / p50 / p90 in microseconds for the final GCC 16.2 `-O2` run. The prior native column is the earlier Plan E `-O3` DLL run with the same test harness. The repeat column gives the medians from a second run of the final DLL.

| 64 KiB swizzled layout | Rust | Prior native p50 | Tuned native | Repeat Rust / native p50 |
| --- | ---: | ---: | ---: | ---: |
| 128×64, 32 KiB | 1.373 / 1.378 / 1.393 | 0.893 | 0.571 / 0.577 / 0.582 | 1.413 / 0.582 |
| 512×512, 1 MiB | 43.425 / 43.938 / 44.702 | 39.350 | 33.087 / 33.325 / 33.471 | 44.125 / 33.500 |
| 2048×1024, 8 MiB | 455.351 / 460.433 / 479.001 | 466.761 | 377.095 / 388.857 / 398.320 | 472.950 / 389.250 |
| 2048×1024, 16 pairs | 959.544 / 961.841 / 995.639 | 959.237 | 770.661 / 785.380 / 813.006 | 987.586 / 806.019 |

On the four matched cases, tuned median time was about 58%, 24%, 16% and 18% lower than Rust respectively in the final run. The 8 MiB payload reached 20.09 GiB/s in the single-pair case and 9.95 GiB/s in the rotating case. Plan construction and release medians were 0.604, 2.555 and 6.514 µs for the three sizes. Shared lookup took 0.058, 0.060 and 0.070 µs. Pairing rows unconditionally regressed the small cases and the fixed-32 probe, so the paired path is limited to wide rows with smaller chunks.

Final GCC `-O3` medians were 0.600, 33.718, 388.304 and 780.181 µs. With `-O3 -flto` they were 0.611, 34.411, 404.515 and 883.519 µs, with a 776.648–927.792 µs p10–p90 span on the rotating case. MSVC 19.29 x64 `/O2` was also byte-exact in the single-row portable comparison and measured 0.575, 33.185, 439.975 and 868.237 µs. On the separate fixed-32 probe, GCC `-O3` intrinsic, portable and inline-assembly medians were 260.752, 262.955 and 265.930 µs respectively. Their p10–p90 intervals overlapped. The normal build retains GCC `-O2`; the native switch remains off by default.

These are standalone copy and correctness results. A controlled gameplay comparison still needs matched internal resolution, save and camera route, cache state, BC7 mode, and frame-generation settings. Submission starvation and the rendering artifacts cannot be attributed or closed from the synthetic tests.

The follow-up changes are in native `preload.cpp`, formats `texture.rs`, and GPU `texture.rs`, `texture/ahead.rs`, `draw.rs`, `descriptor/host.rs`, and `host.rs`. Tests passed for 21 texture layout cases per final GCC variant, 10 GPU texture cases per backend, 50 descriptor cases, and the dirty-range coalescing case. The separate D3D12 readback with the watched-direct switch confirmed that the direct path was used and returned the expected bytes.
