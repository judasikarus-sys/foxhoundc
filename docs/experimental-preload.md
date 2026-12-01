# Patch C phase 1 — hybrid preload experiment

Existing DirectStorage workers already overlap file access, CPU zlib/BCPack
decoding, and independent D3D12 copy-queue uploads. They start only submitted
requests and preserve title completion order. The first-upload path stages
fresh textures, holds resources through its copy fence, and publishes texture
slots through the existing completion callbacks. Patch C reuses these paths.

## Baseline before Patch C

The experimental log from the December 1 16:57 run recorded 61 frame timing
windows. The median of their medians was 33.5 ms, and the last reported
window was 565.3 ms. Existing upload-ahead telemetry reported 20,000
uploads and 891 MB at its last milestone, about 0.3 ms average elapsed
latency, 173 refusals, and 203 waits by lists. This was the reported black
screen investigation, so these values describe scheduling and present
timing rather than visually verified gameplay. The baseline DirectStorage
test run passed 19 cases, with one benchmark skipped.

## Phase 1

- The optional C++20 policy caps speculative copy-queue load based on in-flight
  depth, host pressure, available VRAM headroom, and top-mip urgency. Queue
  depth is a backlog proxy for engine load. Rust atomically reserves bytes
  against the chosen budget and gives rejected uploads back to the existing
  list path. A minimum charge also bounds tiny requests.
- DirectStorage adds zlib intermediate bytes to the existing in-flight
  budget and reuses storage-worker scratch. Idle reuse is capped at 4 MiB per
  buffer and 64 MiB process-wide. The existing DirectStorage ordering and
  upload resource state handling remain in use.
- Logs report CPU decode and destination wall time, scratch reuse and idle
  bytes, upload reservations and depth, wall time to the copy fence, and
  command-list waits. Fence wall time includes queue wait. It is not a GPU
  timestamp or a direct measure of copy engine utilisation.
- BCPack stays on CPU, using the independently selected Rust or native BC7
  backend. The optional Fortran and assembly components are retained.

Use the experimental launcher with -Preload TILL. FRÅN and FRAN both select
the existing behaviour, which is the default. Keep the same backend, save,
resolution, and cache across both runs.

Add -PreloadCache TILL to enable the separate BC7 file cache under the
experimental cache directory. Lookups run on existing storage workers,
and writes run on the Windows thread pool with up to eight pending entries.
Versioned files carry a BLAKE3 input key and output checksum. Misses,
conflicts, and checksum failures fall back to decoding. The cache uses
1,024 replacement slots and a 256 KiB payload limit per entry. Set
-CacheDir to a dedicated NVMe directory if desired.
HLSL compute kernels have yet to be added. The standalone GPU readback tests could not initialise the required Shader Model on this Windows 10 test setup. A controlled
gameplay A/B and review of the existing copy-queue device-error path remain
necessary before expanding the experiment.

## Plan C continuation on unstable

Hybrid preload separates detiling from copy submission. It requests eight
below-normal-priority preparation workers by default, capped at available
logical CPUs minus two on machines with at least three logical CPUs. Use the launcher’s `-PreloadWorkers` option or set
`VICTORY_PRELOAD_WORKERS` when running the binary directly. Both preparation and copy submission take top
mips first, preserving FIFO within each priority. Ordinary work leaves
16 MiB of the normal budget available for urgent work.

Admission charges title bytes and the D3D12 upload footprint before staging
allocation. The reservation covers preparation, ready work, and outstanding
copy fences. The existing staging pool and upload-ahead copy queue are shared
by the pipeline. The workers also reuse the existing read scratch, retaining
up to 4 MiB per worker and 32 MiB total. The copy workers can each have a
batch in flight while preparation continues. A draw can take over an upload that is still queued
or prepared. A draw touching an actively copied texture synchronizes only
with that texture. The existing decoration-bake completion path stays in use.

The job checks its staging and host generation before preparation, before
copy recording, and when retiring the fence. Descriptor publication also
checks the descriptor key and current host generation. Failed or stale
uploads make the slot due again. Staging stays leased until the batch fence
completes or the device is removed.

Use `-Backend FRAN -Preload TILL -PreloadCache FRAN` for initial validation.
BC7 TILL remains independently selectable. The hybrid logs report preparation
queue delay and detiling time, sampled and peak outstanding depth, reserved
bytes, copy-fence time, and end-to-end completion time. Time with pending
preparation and no ready or active upload batch is a starvation proxy.
Use the existing `victory_gpu::frame_times` lines for stalls above 50 ms and
100 ms and for p95, p99, and worst present intervals.
