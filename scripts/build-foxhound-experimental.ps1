[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$AgilityDir,
    [string]$GccBin = 'G:\msys64\ucrt64\bin',
    [switch]$FortranRam,
    [string]$BuildDir,
    [string]$BundleDir,
    [switch]$CheckNumerics
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$build = if ($BuildDir) { $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($BuildDir) } else { Join-Path $root 'target/experimental-build' }
$bundle = if ($BundleDir) { $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($BundleDir) } else { Join-Path $root 'target/foxhound-experimental' }
$bin = Join-Path $bundle 'target/release'
$obj = Join-Path $build 'native'
$native = Join-Path $root 'crates/experimental-memory/native'
$gcc = Join-Path $GccBin 'gcc.exe'
$gxx = Join-Path $GccBin 'g++.exe'
$objdump = Join-Path $GccBin 'objdump.exe'
$core = Join-Path $AgilityDir 'D3D12Core.dll'
$license = Join-Path $AgilityDir 'LICENSE.txt'
$signature = Get-AuthenticodeSignature -LiteralPath $core
if ($signature.Status -ne 'Valid' -or $signature.SignerCertificate.Subject -notmatch 'Microsoft Corporation') {
    throw 'A Microsoft-signed D3D12Core.dll is required.'
}
Get-Item -LiteralPath $license, $gcc, $gxx, $objdump | Out-Null
$target = & $gcc -dumpmachine
if ($LASTEXITCODE -or $target -ne 'x86_64-w64-mingw32') { throw 'Expected an x64 Windows GCC toolchain.' }
$originalPath = $env:Path
$env:Path = "$GccBin;$originalPath"
try {
    New-Item -ItemType Directory -Force -Path $obj, $bin, (Join-Path $bin 'D3D12'), (Join-Path $bundle 'scripts') | Out-Null
    & $gcc -std=c17 -O2 -fno-lto -Wall -Wextra -Werror -c (Join-Path $native 'memory.c') -o (Join-Path $obj 'memory.o')
    if ($LASTEXITCODE) { throw 'Native C interface compilation failed.' }
    $ramFlags = @()
    $ramObjects = @()
    $ramLinkFlags = @()
    if ($FortranRam) {
        $gfortran = Join-Path $GccBin 'gfortran.exe'
        $ramObject = Join-Path $obj 'texture_ram.o'
        & $gfortran -cpp -std=f2018 -O2 -Wall -Wextra -Werror -J $obj -c (Join-Path $native 'texture_ram.f90') -o $ramObject
        if ($LASTEXITCODE) { throw 'Fortran RAM texture cache build failed.' }
        $ramFlags = @('-DFOX_TEXTURE_FORTRAN')
        $ramObjects = @($ramObject)
        $ramLinkFlags = @('-Wl,--exclude-symbols=fox_fram_create_v1:fox_fram_destroy_v1:fox_fram_request_v1:fox_fram_read_batch_v1:fox_fram_stats_v1')
    }
    & $gxx -std=c++20 -O2 -fno-lto -Wall -Wextra -Werror @ramFlags -c (Join-Path $native 'preload.cpp') -o (Join-Path $obj 'preload.o')
    if ($LASTEXITCODE) { throw 'Native preload policy build failed.' }
    & $gxx -std=c++20 -O2 -fno-lto -Wall -Wextra -Werror -c (Join-Path $native 'preload_cache.cpp') -o (Join-Path $obj 'preload_cache.o')
    if ($LASTEXITCODE) { throw 'Native preload cache build failed.' }
    & $gcc -x assembler-with-cpp -c (Join-Path $native 'resource_admin.asm') -o (Join-Path $obj 'resource_admin.o')
    if ($LASTEXITCODE) { throw 'Resource assembly build failed.' }
    $dll = Join-Path $bin 'fox_bc7_entropy.dll'
    & $gxx -std=c++17 -O2 -fno-lto -Wall -Wextra -Werror -shared -static-libgcc -static-libstdc++ (Join-Path $native 'bc7_entropy.cpp') (Join-Path $native 'bc7_blocks.cpp') (Join-Path $obj 'memory.o') (Join-Path $obj 'preload.o') (Join-Path $obj 'preload_cache.o') (Join-Path $obj 'resource_admin.o') @ramObjects @ramLinkFlags -o $dll
    if ($LASTEXITCODE) { throw 'Native BC7 DLL build failed.' }
    if ($CheckNumerics) {
        $gfortran = Join-Path $GccBin 'gfortran.exe'
        & $gcc -std=c17 -O3 -Wall -Wextra -Werror -c (Join-Path $native 'bc7_check.c') -o (Join-Path $obj 'numerical-check.o')
        if ($LASTEXITCODE) { throw 'Numerical test harness compilation failed.' }
        & $gfortran -std=f2018 -O3 -Wall -Wextra -Werror -J $obj -c (Join-Path $native 'cache_analytics.f90') -o (Join-Path $obj 'fortran.o')
        if ($LASTEXITCODE) { throw 'Optional Fortran numerical build failed.' }
        $check = Join-Path $obj 'numerical-check.exe'
        & $gxx -std=c++20 -O3 -Wall -Wextra -Werror (Join-Path $native 'resources.cpp') (Join-Path $native 'bc7_entropy.cpp') (Join-Path $obj 'numerical-check.o') (Join-Path $obj 'fortran.o') (Join-Path $obj 'resource_admin.o') -o $check
        if ($LASTEXITCODE) { throw 'Numerical test harness link failed.' }
        & $check
        if ($LASTEXITCODE) { throw 'Numerical test harness failed.' }
    }
    $imports = & $objdump -p $dll
    if ($LASTEXITCODE) { throw 'Native DLL import inspection failed.' }
    foreach ($dep in ($imports | Select-String 'DLL Name:\s*(.+)$')) {
        $name = $dep.Matches[0].Groups[1].Value.Trim()
        if ($name -like 'api-ms-win-*' -or (Test-Path -LiteralPath (Join-Path $env:SystemRoot "System32/$name"))) { continue }
        Copy-Item -LiteralPath (Join-Path $GccBin $name) -Destination $bin
    }
} finally {
    $env:Path = $originalPath
}

Push-Location $root
try {
    cargo build --offline --locked --release --target-dir $build -p victory --features native-bc7,hybrid-preload
    if ($LASTEXITCODE) { throw 'Foxhound release build failed.' }
} finally {
    Pop-Location
}
Copy-Item -LiteralPath (Join-Path $build 'release/victory.exe') -Destination $bin
foreach ($file in @($core, $license)) {
    $destination = Join-Path (Join-Path $bin 'D3D12') (Split-Path -Leaf $file)
    if ((Get-Item -LiteralPath $file).FullName -ne $destination) {
        Copy-Item -LiteralPath $file -Destination $destination
    }
}
Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'play-foxhound.ps1') -Destination (Join-Path $bundle 'scripts')
Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'launch-foxhound-experimental.ps1') -Destination (Join-Path $bundle 'Launch-Foxhound-Experimental.ps1')
Copy-Item -LiteralPath (Join-Path $root 'LICENSE'), (Join-Path $root 'THIRD_PARTY_NOTICES.md') -Destination $bundle
Copy-Item -LiteralPath (Join-Path $native '../license') -Destination (Join-Path $bundle 'LICENSE-EXPERIMENTAL.txt')
Copy-Item -LiteralPath (Join-Path $root 'docs/experimental-bc7.md') -Destination (Join-Path $bundle 'README.md')
Copy-Item -LiteralPath (Join-Path $root 'docs/experimental-preload.md') -Destination (Join-Path $bundle 'PRELOAD.md')
Copy-Item -LiteralPath (Join-Path $root 'docs/texture-ram-offloading.md') -Destination (Join-Path $bundle 'TEXTURE-RAM.md')
Write-Output "Experimental bundle $bundle"
