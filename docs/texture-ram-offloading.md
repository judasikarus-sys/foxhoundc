# Plan G texture RAM pilot

The amended study caps the decoded texture cache at **16 GiB (17,179,869,184 bytes)**. The initial comparison holds native BC7, native detile, hybrid preload, NVMe, and prefetch settings constant across both arms. VRAM placement, descriptor publication, resource barriers, GPU fences, and destruction stay with the existing renderer.

## Audit and scope

| Subsystem | Existing behavior | Plan G pilot |
| --- | --- | --- |
| Residency and lifetime | DXGI local and non-local budgets, pressure hysteresis, texture pools and a non-local fallback already exist. Staging allocations survive lists or copy fences. | Collects both DXGI budget groups and staging footprint. Leaves existing GPU lifetime and placement decisions in place. |
| Texture refresh and upload | Pinned guest memory, staging-pool reuse, native detiling, generation validation and deferred descriptor publication are in place. Plan C copies eligible first uploads asynchronously. | Reports recorded prelude texture footprint and repeat refresh uploads. Footprint is a transfer proxy, not a PCIe hardware counter. |
| DirectStorage BC7 | Existing priority workers read or decompress inputs, run Rust or native BC7, and publish guest destinations in order. | Eligible file-backed BC7 requests may reuse decoded bytes on the same workers. Guest-memory sources and comparison mode bypass the RAM tier. |
| RAM and NVMe | Existing staging/scratch and native detile metadata are reusable. The optional BC7 disk cache has an asynchronous writer and a separate switch. | Adds native bounded RAM ownership for decoded BC7 only. No new disk I/O, compressed-payload store, or detiled texture cache. |
| Prediction and prefetch | Fortran demand EMA is independently benchmarked. Plan C handles uploads that have already been requested. | The predictor is unwired. No safe predicted-request stream or speculative GPU re-upload was added. |

The RAM tier grows on demand. It hashes the current compressed bytes, decoded length and decoder selection, so changes to a payload cannot hit a prior generation by address. DirectStorage uses a single immutable set of tables per process. The native cache serializes copies and publication, retains one resident entry per identity and evicts least-recently-used CPU-only copies. Holds on live GPU resources never pass to the cache. Concurrent misses can still decode the same input independently.

The effective cap is the lower of the configured cap and half of physical/commit headroom above 8 GiB, less live texture staging and charged in-flight I/O. Existing memory-pressure hysteresis may bring it to zero. Reevaluation occurs on cache access. Charges include estimated per-entry metadata and live I/O/staging counters. They are not total resident process bytes. Oversize, failed, and denied entries fall back to the existing decoder.

`VICTORY_RAM_STATS=TILL` logs the trial window with DXGI, process working set, system headroom and recorded uploads. The existing frame-time and submission telemetry remains available. DirectStorage logs cumulative BC7 request-ready time from the source read through guest destination delivery. This is CPU readiness. GPU-ready latency, true PCIe traffic and frame pacing require the separate gameplay capture.

## Build and manual comparison

Build the experimental bundle using the existing script and a Microsoft-signed Agility runtime folder. The binary feature that provides the ABI is `hybrid-preload`; the runtime hybrid switch remains `FRAN` for this study.

```powershell
.\scripts\build-foxhound-experimental.ps1 -AgilityDir $SignedAgilityDir
.\scripts\build-launcher.ps1
```

Use two isolated cache directories initialized to the same state. Run the same save and camera route on each. The commands use 1440p output, Series X and DLSS Balanced with Frame Generation off. Confirm 1484×835 internal resolution in the run logs.

```powershell
$launch = '.\target\foxhound-experimental\Launch-Foxhound-Experimental.ps1'
$study = @{
    Game = $GameExe
    StreamlineDir = $StreamlineDir
    Resolution = '1440'
    Dlss = 'balanced'
    Backend = 'TILL'
    NativeDetile = 'FRAN'
    Preload = 'FRAN'
    PreloadCache = 'FRAN'
    RamCacheGB = 16
    RamStudy = $true
    NoPrepare = $true
}
& $launch @study -RamOffload FRAN -CacheDir $IsolatedControlCache
& $launch @study -RamOffload TILL -CacheDir $IsolatedRamCache
```

`-RamStudy` holds `VICTORY_THIN=1`, `VICTORY_THIN_BAKE=2` and `VICTORY_TEXTURE_NO_WAIT=0` constant. The C# launcher has a separate default-off Texture RAM cache option. `TILL` enables the cache and `FRAN` or `FRÅN` disables it. Larger numeric budgets are clamped to 16 GiB by the runtime. Prefetch and combined NVMe trials remain blocked pending a safe payload lifecycle. There is no prefetch-enabled launch command for this implementation.

The [comparison workbook](benchmarks/foxhound-ram-offloading-performance.xlsx) keeps standalone measurements separate from unfilled gameplay fields.

## Standalone validation

The pre-change replay of the synthetic 1,024-block native BC7 fixture had a median of 237.0 µs across five runs. In a separate matched one-block fixture, five release test repetitions of 512 requests per mode measured median batch means of 15.999 µs without the cache, 16.404 µs on cold misses, and 0.177 µs on warm lookups. Each warm repetition had 512 hits. The cold path includes content hashing and insertion, and every call checked the output bytes. These timings exclude file I/O and GPU execution. They do not establish a benefit at a 16 GiB working set.

The release DirectStorage tests passed 21 cases each with RAM off and on, including raw and zlib reuse, byte-exact reconstruction, concurrent duplicate insertion and reclamation on a zero budget. The native C/C++20 build, hybrid-capable app build, Rust-only build check and C# build passed. The PowerShell launcher passed both modes with `-Check`, which does not launch the game. Hardware execution, shader validation and in-game artifact status remain unverified for this pilot.

Measured runs and native binaries are under `target/native-benchmarks/ram-offload`. The implementation is in the native preload C ABI and Rust bridge, GPU residency and texture diagnostics, DirectStorage’s decode/cache path, and both launchers. The workbook is a local artifact under the existing policy, with no allowlist changes.
## Fortran RAM engine

Build the optional ISO_C_BINDING backend with GNU Fortran 16.2.0 or a compatible compiler. The release build uses Fortran 2018 and O2, alongside the existing GNU C++20 cache bridge at O2. The DLL does not import libgfortran. A build without `-FortranRam` keeps the reference cache and accepts the same cache ABI.

```powershell
.\scripts\build-foxhound-experimental.ps1 -AgilityDir $SignedAgilityDir -FortranRam
.\scripts\bench-texture-ram.ps1
```

For the matched gameplay commands above, add `-RamBackend Fortran` for the Fortran arm. Keep the reference arm on `-RamBackend Reference`. The reference is still the default and is used if the Fortran backend is absent or creation fails. The developer-only `VICTORY_RAM_POLICY=ADAPTIVE` setting for direct runtime launches gives an old, recently reused entry a second chance against a single-use neighbor at insertion. LRU is the default. Adaptive prediction only informs CPU cache retention.

Fortran owns the hash index, full 32-byte content identity, recency lists, counters, and 16,384 reusable metadata slots. Texture payloads allocate on demand. When an insertion evicts an entry with the exact same size, the cache can reuse its allocation. Distinct entries retain the existing 256-byte accounting charge. The Fortran arena also counts toward the hard 16 GiB cap. Each request uses the runtime's existing pressure-adjusted byte budget. The existing cache mutex protects lookups, copies, batched reads and eviction. D3D12 ownership, GPU upload and the Rust decoder fallback follow the original path.

The standalone benchmark uses 16 KiB, 64 KiB, 256 KiB, 1 MiB and 2 MiB synthetic payloads, 1 and 8 threads, and 50% and 75% mixed hit rates with five runs per configuration. Same-size eviction is a separate experiment. The AMD64 candidate only changes the 32-byte equality check, and is built by the benchmark script alone. The benchmark does not measure hardware cache counters, GPU activity, frame pacing or residency. Cache-ready timing from gameplay remains a separate measurement.
