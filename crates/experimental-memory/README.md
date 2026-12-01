# Patch A — BCPack BC7 experiments

- `native/bc7_entropy.cpp` decodes entropy records. The scheduler preserves lane order and the shared eight-byte limit per round. Window lookup and reciprocal arithmetic reduce work inside each rANS step.
- `native/bc7_blocks.cpp` reconstructs endpoints and indices using the dictionary and a 256-block history, then packs standard BC7 blocks. It follows the format constants and behavior in Foxhound's `crates/victory-formats/src/bcpack.rs`.
- `native/memory.c` provides the combined C ABI in `native/bc7_decode.h`. It borrows caller-provided input, output, tables, and reusable scratch. This avoids cross-language allocation and extra copies at the ABI.
- `native/resources.cpp` and `native/cache_analytics.f90` implement the same endpoint batch kernel. GNU x64 C++ builds select AVX2 at runtime and use scalar code otherwise. Fortran uses ISO_C_BINDING with bounded integer arithmetic and explicit 16-bit wrapping. The main C++ decoder performs its own endpoint and index reconstruction in block order.
- `native/resource_admin.asm` implements the optional per-worker statistics ABI in `native/bc7_stats.h` using GNU assembler syntax and the Windows x86-64 calling convention. Callers own the counters and can aggregate them after workers stop. The Pascal and Fortran statistics implementations are archived under `archive/`.
- `src/lib.rs` uses the caller-provided reference function by default. The Windows-only `native-entropy` feature enables the full native decoder. When that feature is enabled, Windows needs `fox_bc7_entropy.dll` at load time, even if the runtime switch selects the reference function. A native error triggers the reference function, which must overwrite any partial output.
- `.gitignore` excludes local build and benchmark artifacts.

## Runtime switch

Read `native_bc7_requested()` once during setup and pass the result to `decode_bc7`. The isolated test harness does this already.

| `VICTORY_BC7_NATIVE` | Selected backend |
|---|---|
| `TILL` | Request the native backend in a Windows build with `native-entropy` |
| `FRAN` or unset | Rust reference |

Values are case-insensitive. Unrecognised values use the Rust reference. This setting applies to the test harness and to Foxhound DirectStorage when built with native-bc7. See ../../docs/experimental-bc7.md for the separate launcher.

```powershell
$env:VICTORY_BC7_NATIVE = 'TILL'
.\tests\compare-reference.ps1
$env:VICTORY_BC7_NATIVE = 'FRAN'
.\tests\compare-reference.ps1
```

## Local verification

In PowerShell with the MSYS2 UCRT64 compiler directory on PATH, run:

```powershell
.\tests\compare-reference.ps1
$env:FOX_BC7_BENCH = '1'
.\tests\compare-reference.ps1
```

The script generates a temporary copy of the Rust fixtures under `target/native-check` and compares byte-for-byte results. It checks rANS records across six stream sizes, reconstructs 4,096 blocks across all eight modes with the repository dictionary, and checks full native dispatch and the reference fallback. The throughput run uses a synthetic 1,024-block stream.

To check and benchmark the endpoint kernels independently, run the following from the crate in the MSYS2 UCRT64 shell:

```sh
mkdir -p target/native-check
gcc -std=c17 -O3 -Wall -Wextra -Werror -c native/bc7_check.c -o target/native-check/check.o
g++ -std=c++17 -O3 -Wall -Wextra -Werror -c native/resources.cpp -o target/native-check/cpp.o
g++ -std=c++17 -O3 -Wall -Wextra -Werror -c native/bc7_entropy.cpp -o target/native-check/entropy.o
gfortran -std=f2018 -O3 -Wall -Wextra -Werror -J target/native-check -c native/cache_analytics.f90 -o target/native-check/fortran.o
gcc -x assembler-with-cpp -c native/resource_admin.asm -o target/native-check/stats.o
g++ target/native-check/{check,cpp,entropy,fortran,stats}.o -o target/native-check/check.exe
target/native-check/check.exe
```

The C harness checks the worker statistics from a Windows x64 executable, including a null pointer, counter wraparound, and unsigned peak comparisons. The endpoint benchmark covers all 256 residual values at every precision from 0 to 16. Its inputs are preassembled, so the timings measure only the kernel. Verification with representative title streams and gameplay measurements are pending.

### NB: Till to enable, fran til fellback to rust.
