[CmdletBinding()]
param(
    [string]$GccBin = 'G:\msys64\ucrt64\bin',
    [string]$OutputDir = 'target/g3-benchmarks'
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$native = Join-Path $root 'crates/experimental-memory/native'
$out = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($OutputDir)
$originalPath = $env:Path
$env:Path = "$GccBin;$originalPath"
try {
    New-Item -ItemType Directory -Force -Path $out | Out-Null
    $fortran = Join-Path $out 'texture_ram.o'
    $asmFortran = Join-Path $out 'texture_ram_asm.o'
    $asm = Join-Path $out 'texture_ram_keys.o'
    $src = Join-Path $native 'texture_ram.f90'
    $flags = @('-cpp', '-std=f2018', '-O2', '-Wall', '-Wextra', '-Werror', '-J', $out)
    & gfortran @flags -c $src -o $fortran
    if ($LASTEXITCODE) { throw 'Fortran cache compilation failed.' }
    & gfortran @flags -DFOX_TEXTURE_ASM -c $src -o $asmFortran
    if ($LASTEXITCODE) { throw 'Fortran assembly candidate compilation failed.' }
    & gcc -x assembler-with-cpp -c (Join-Path $native 'texture_ram_keys.asm') -o $asm
    if ($LASTEXITCODE) { throw 'Windows x64 key comparison compilation failed.' }
    $preload = Join-Path $out 'preload.o'
    & g++ -std=c++20 -O2 -Wall -Wextra -Werror -DFOX_TEXTURE_FORTRAN -c (Join-Path $native 'preload.cpp') -o $preload
    if ($LASTEXITCODE) { throw 'Cache ABI compilation failed.' }
    $check = Join-Path $out 'check.o'
    & g++ -std=c++20 -O2 -Wall -Wextra -Werror -c (Join-Path $native 'texture_ram_check.cpp') -o $check
    if ($LASTEXITCODE) { throw 'Benchmark harness compilation failed.' }
    $plain = Join-Path $out 'texture-ram.exe'
    $accelerated = Join-Path $out 'texture-ram-asm.exe'
    & g++ $preload $check $fortran -o $plain
    if ($LASTEXITCODE) { throw 'Reference and Fortran benchmark link failed.' }
    & g++ $preload $check $asmFortran $asm -o $accelerated
    if ($LASTEXITCODE) { throw 'Assembly candidate link failed.' }
    $raw = Join-Path $out 'texture-ram.csv'
    'backend,size_bytes,threads,hit_percent,repeat,cold_miss_ns,cold_insert_ns,warm_hit_ns,mixed_wall_ns_per_op,mixed_ops_per_sec,churn_insert_ns,private_delta_bytes,charged_bytes,evictions' | Set-Content $raw
    foreach ($repeat in 1..5) {
        foreach ($size in 0..4) {
            foreach ($threads in 1, 8) {
                foreach ($hitPercent in 50, 75) {
                    $modes = @('reference', 'fortran', 'fortran-asm')
                    foreach ($offset in 0..2) {
                        $mode = $modes[($offset + $repeat - 1) % $modes.Length]
                        $exe = if ($mode -eq 'fortran-asm') { $accelerated } else { $plain }
                        $row = & $exe $mode $size $threads $repeat $hitPercent
                        if ($LASTEXITCODE -or -not $row) { throw "Benchmark failed for $mode size index $size run $repeat." }
                        Add-Content $raw $row
                    }
                }
            }
        }
    }
    Get-FileHash $plain, $accelerated -Algorithm SHA256 | Format-Table -AutoSize | Out-String | Set-Content (Join-Path $out 'binary-hashes.txt')
    Write-Output $raw
} finally {
    $env:Path = $originalPath
}
