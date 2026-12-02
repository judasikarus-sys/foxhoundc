[CmdletBinding()]
param(
    [string]$Game,
    [string]$CacheDir,
    [ValidateSet('TILL', 'FRAN', 'FRÅN')][string]$Backend = 'FRAN',
    [ValidateSet('TILL', 'FRAN', 'FRÅN')][string]$Preload = 'FRAN',
    [ValidateSet('TILL', 'FRAN', 'FRÅN')][string]$PreloadCache = 'FRAN',
    [ValidateSet('1440', '3440', '1080to1440', '4k')][string]$Resolution = '1440',
    [ValidateSet('off', 'dlaa', 'quality', 'balanced', 'performance')][string]$Dlss = 'off',
    [switch]$SeriesS,
    [switch]$FrameGen,
    [string]$StreamlineDir,
    [switch]$CaptureBc7,
    [switch]$CompareBc7,
    [switch]$NoPrepare,
    [switch]$Check,
    [ValidateRange(1, 256)][int]$PreloadWorkers = 8,
    [ValidateSet('TILL', 'FRAN', 'FRÅN')][string]$NativeDetile = 'FRAN',
    [ValidateSet('TILL', 'FRAN', 'FRÅN')][string]$RamOffload = 'FRAN',
    [ValidateRange(1, 16)][int]$RamCacheGB = 16,
    [ValidateSet('Reference', 'Fortran')][string]$RamBackend = 'Reference',
    [switch]$RamStudy
)

$ErrorActionPreference = 'Stop'
$binary = Join-Path $PSScriptRoot 'target/release/victory.exe'
$dll = Join-Path $PSScriptRoot 'target/release/fox_bc7_entropy.dll'
$agility = Join-Path $PSScriptRoot 'target/release/D3D12/D3D12Core.dll'
$play = Join-Path $PSScriptRoot 'scripts/play-foxhound.ps1'
foreach ($path in $binary, $dll, $agility, $play) {
    if (-not (Test-Path -LiteralPath $path -PathType Leaf)) { throw "Missing bundle file $path" }
}
$runtime = Join-Path $env:LOCALAPPDATA 'FoxhoundExperimental'
$backendValue = if ($Backend -eq 'TILL') { 'TILL' } else { 'FRAN' }
if ($CompareBc7) { $backendValue = 'FRAN' }
Write-Host "BC7 native $backendValue"
if ($CompareBc7) { Write-Host 'BC7 compare TILL (Rust output)' }
$preloadValue = if ($Preload -eq 'TILL') { 'TILL' } else { 'FRAN' }
Write-Host "Hybrid preload $preloadValue"
$nativeDetileValue = if ($NativeDetile -eq 'TILL') { 'TILL' } else { 'FRAN' }
Write-Host "Native texture detile $nativeDetileValue"
if ($preloadValue -eq 'TILL') { Write-Host "Hybrid preload CPU workers requested $PreloadWorkers" }
$preloadCacheValue = if ($preloadValue -eq 'TILL' -and $PreloadCache -eq 'TILL') { 'TILL' } else { 'FRAN' }
Write-Host "Hybrid BC7 cache $preloadCacheValue"
$ramValue = if ($RamOffload -eq 'TILL') { 'TILL' } else { 'FRAN' }
if (($RamStudy -or $ramValue -eq 'TILL') -and ($preloadValue -eq 'TILL' -or $PreloadCache -eq 'TILL')) {
    throw 'The RAM texture trial requires hybrid preload and its disk cache off.'
}
Write-Host "Texture RAM cache $ramValue (cap $RamCacheGB GiB, requested backend $RamBackend)"
Write-Host "Display $Resolution DLSS $Dlss Frame Generation $([bool]$FrameGen)"
if ($StreamlineDir) {
    $StreamlineDir = (Resolve-Path -LiteralPath $StreamlineDir).Path
    Write-Host "Streamline directory $StreamlineDir"
}
Write-Host "Experimental runtime $runtime"
$cache = if ($CacheDir) {
    $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($CacheDir)
} else {
    Join-Path $runtime 'cache'
}
Write-Host "Experimental cache $cache"
if ($Game) {
    $gamePath = Get-Item -LiteralPath $Game
    $gameDir = if ($gamePath.PSIsContainer) { $gamePath.FullName } else { $gamePath.DirectoryName }
    Write-Host "Game directory $gameDir"
} elseif (-not $Check) {
    throw 'Pass -Game with the title executable or its directory.'
}
if ($Check) { return }
$overrides = @{ VICTORY_BC7_NATIVE = $backendValue; VICTORY_HYBRID_PRELOAD = $preloadValue; VICTORY_PRELOAD_CACHE = $preloadCacheValue; VICTORY_NATIVE_DETILE = $nativeDetileValue }
if ($RamStudy -or $ramValue -eq 'TILL') {
    $overrides.VICTORY_RAM_OFFLOAD = $ramValue
    $overrides.VICTORY_RAM_CACHE_GB = [string]$RamCacheGB
    $overrides.VICTORY_RAM_BACKEND = $RamBackend.ToUpperInvariant()
    $overrides.VICTORY_RAM_STATS = 'TILL'
    $overrides.VICTORY_RAM_PREFETCH = 'FRAN'
    $overrides.VICTORY_DSTORAGE_WORKERS = '12'
    $overrides.VICTORY_NVME_OFFLOAD = 'FRAN'
    $overrides.VICTORY_THIN = '1'
    $overrides.VICTORY_THIN_BAKE = '2'
    $overrides.VICTORY_TEXTURE_NO_WAIT = '0'
    $overrides.VICTORY_STREAMLINE_PRESENT = '1'
}
if ($preloadValue -eq 'TILL') { $overrides.VICTORY_PRELOAD_WORKERS = [string]$PreloadWorkers }
if ($CompareBc7) { $overrides.VICTORY_BC7_COMPARE = 'TILL' }
if ($CaptureBc7) {
    $overrides.VICTORY_BCPACK_SAMPLES = Join-Path $runtime ("bc7-captures/" + [guid]::NewGuid().ToString('N'))
    Write-Host "BCPack captures $($overrides.VICTORY_BCPACK_SAMPLES)"
}

$saved = @{}
Get-ChildItem Env:VICTORY_* -ErrorAction SilentlyContinue | ForEach-Object { $saved[$_.Name] = $_.Value }
$savedLocal = $env:LOCALAPPDATA
try {
    Get-ChildItem Env:VICTORY_* -ErrorAction SilentlyContinue | ForEach-Object { Remove-Item -LiteralPath "Env:$($_.Name)" }
    $env:LOCALAPPDATA = $runtime
    $env:VICTORY_GAME_DIR = $gameDir
    $env:VICTORY_DATA_DIR = Join-Path $runtime 'saves'
    $env:VICTORY_CACHE_DIR = $cache
    if ($StreamlineDir) { $env:VICTORY_STREAMLINE_DIR = (Resolve-Path -LiteralPath $StreamlineDir).Path }
    & {
        # Windows PowerShell 5.1 turns redirected native stderr into error records.
        # Let the play script consume them and check the native exit code.
        $ErrorActionPreference = 'Continue'
        & $play -Exe $gamePath.FullName -Res $Resolution -Dlss $Dlss -SeriesS:$SeriesS -FrameGen:$FrameGen -NoPrepare:$NoPrepare -More $overrides
    }
} finally {
    $env:LOCALAPPDATA = $savedLocal
    Get-ChildItem Env:VICTORY_* -ErrorAction SilentlyContinue | ForEach-Object { Remove-Item -LiteralPath "Env:$($_.Name)" }
    foreach ($key in $saved.Keys) { Set-Item -LiteralPath "Env:$key" -Value $saved[$key] }
}
