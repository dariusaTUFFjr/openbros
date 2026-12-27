<#
.SYNOPSIS
  PC-side Battle Brothers ARM64 preparation script for OpenBros (`openbros-prepared.zip`).
  Hashes all 3 DRM-free GOG binaries (`BattleBrothers.exe`, `msvcp140.dll`, `vcruntime140.dll`),
  rejects SteamStub/encrypted binaries, generates `manifest.json` with SHA-256 digests for every
  compiled ARM64 `.so` + optional `obs_pgo.txt`, and packages `openbros-prepared.zip`.

.EXAMPLE
  .\tools\prepare_for_phone.ps1 -GameDir "C:\GOG Games\Battle Brothers" -CacheDir ".\arm64_cache" -OutZip ".\openbros-prepared.zip"
#>
param(
    [Parameter(Mandatory = $true)]
    [string]$GameDir,
    # Where the translated files are kept. With them, the next run translates only what a new version changes.
    [string]$CacheDir = "",
    [string]$OutZip = "",
    [string]$PgoProfile = "",
    [switch]$RunWslCrossCompile,
    # The m2_headless_boot program inside WSL (built with -DOPENBROS_ENABLE_LLVM=ON).
    [string]$WslTranslator = "/root/openbros/build-recomp/m2_headless_boot",
    [ValidateRange(0, 2)]
    [int]$OptLevel = 1,
    # Parts translated at the same time. 0 = one per CPU core, as far as WSL's free memory allows.
    [ValidateRange(0, 32)]
    [int]$Jobs = 0
)

Set-StrictMode -Version Latest
$ErrorActionPreference = "Stop"

# Only for people who look into the zip: the translated files carry their own version.
$runtimeHeader = Join-Path $PSScriptRoot "..\engine\include\obs\recomp\runtime.h"
$translatorVersion = if ((Get-Content -LiteralPath $runtimeHeader -Raw) -match 'kCurrentTranslator = (\d+)U') { $Matches[1] } else { "unknown" }

$win32Dir = Join-Path $GameDir "win32"
$requiredBins = @("BattleBrothers.exe", "msvcp140.dll", "vcruntime140.dll")
$sourceHashes = [ordered]@{}

Write-Host "== OpenBros PC Prep: Validating DRM-Free GOG Binaries =="
foreach ($bin in $requiredBins) {
    $path = Join-Path $win32Dir $bin
    if (-not (Test-Path -LiteralPath $path)) {
        throw "Missing required Battle Brothers binary: $path"
    }
    $hash = (Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash.ToLowerInvariant()
    $sourceHashes[$bin.ToLowerInvariant()] = $hash
    Write-Host ("  [OK] {0,-20} sha256={1}" -f $bin, $hash.Substring(0, 16))
}

# Refuse a SteamStub/DRM-packed BattleBrothers.exe (it has a .bind section). Reads the PE section
# table directly, so this check never depends on Python being installed.
$bbExe = Join-Path $win32Dir "BattleBrothers.exe"
$stream = [System.IO.File]::OpenRead($bbExe)
try {
    $reader = New-Object System.IO.BinaryReader($stream)
    $stream.Position = 0x3C
    $peOffset = $reader.ReadInt32()
    if ($peOffset -le 0 -or $peOffset + 24 -gt $stream.Length) { throw "$bbExe is not a Windows program." }
    $stream.Position = $peOffset
    if ($reader.ReadUInt32() -ne 0x4550) { throw "$bbExe is not a Windows program." }
    $stream.Position = $peOffset + 6
    $sectionCount = $reader.ReadUInt16()
    $stream.Position = $peOffset + 20
    $optionalSize = $reader.ReadUInt16()
    for ($i = 0; $i -lt $sectionCount; $i++) {
        $stream.Position = $peOffset + 24 + $optionalSize + 40 * $i
        $sectionName = [System.Text.Encoding]::ASCII.GetString($reader.ReadBytes(8)).TrimEnd([char]0)
        if ($sectionName -eq ".bind") {
            throw "This is the Steam copy of the game. Steam locks BattleBrothers.exe with copy protection (SteamStub), and OpenBros has to read that file to make the Android version. OpenBros does not remove copy protection, so it needs the GOG version, which has none."
        }
    }
    Write-Host "  [OK] Confirmed DRM-free PE32 (no .bind section)."
} finally {
    $stream.Dispose()
}

if ([string]::IsNullOrWhiteSpace($OutZip)) {
    $OutZip = Join-Path $GameDir "openbros-prepared.zip"
}

$staging = Join-Path ([System.IO.Path]::GetTempPath()) ("openbros_prep_" + [System.Guid]::NewGuid().ToString("N"))
New-Item -ItemType Directory -Path $staging -Force | Out-Null

try {
    if ($RunWslCrossCompile) {
        if ([string]::IsNullOrWhiteSpace($CacheDir)) {
            $CacheDir = Join-Path ([Environment]::GetFolderPath("LocalApplicationData")) "OpenBros\translated"
        }
        New-Item -ItemType Directory -Path $CacheDir -Force | Out-Null
        $wslGameDir = (& wsl -u root -e wslpath -a $GameDir).Trim()
        $wslCacheDir = (& wsl -u root -e wslpath -a $CacheDir).Trim()
        if ($Jobs -eq 0) {
            $cores = [int]((& wsl -u root -e nproc) | Select-Object -First 1)
            $freeMb = [int]((& wsl -u root -e awk '/MemAvailable/ {print int($2 / 1024)}' /proc/meminfo) | Select-Object -First 1)
            $Jobs = [Math]::Max(1, [Math]::Min($cores, [Math]::Floor($freeMb / 800)))
        }
        Write-Host "== Running WSL ARM64 cross-compiler (opt=O$OptLevel, $Jobs at a time) =="
        & wsl -u root -e $WslTranslator $wslGameDir --cache $wslCacheDir --opt $OptLevel --jobs $Jobs --target arm64
        if ($LASTEXITCODE -ne 0) {
            throw "WSL ARM64 cross-compilation failed (exit code $LASTEXITCODE)."
        }
    }

    $fileHashes = [ordered]@{}
    if (-not [string]::IsNullOrWhiteSpace($CacheDir) -and (Test-Path -LiteralPath $CacheDir)) {
        $parts = @(Get-ChildItem -LiteralPath $CacheDir -File | Where-Object {
            $_.Name -match "^batch_(bb|msvcp140|vcruntime140)_O${OptLevel}_\d+\.so`$"
        } | Sort-Object Name)
        foreach ($p in $parts) {
            Copy-Item -LiteralPath $p.FullName -Destination (Join-Path $staging $p.Name)
            $fileHashes[$p.Name] = (Get-FileHash -LiteralPath $p.FullName -Algorithm SHA256).Hash.ToLowerInvariant()
        }
        Write-Host ("  [OK] Staged {0} compiled ARM64 cache file(s)." -f $parts.Count)
    }

    foreach ($image in @("bb", "msvcp140", "vcruntime140")) {
        # The translator writes the mark when every part of a file is there.
        $finished = -not [string]::IsNullOrWhiteSpace($CacheDir) -and (Test-Path -LiteralPath (Join-Path $CacheDir "batch_${image}_O${OptLevel}.done"))
        if (-not $finished -or -not ($fileHashes.Keys | Where-Object { $_ -like "batch_${image}_*.so" })) {
            throw "No finished translated ARM64 code for '$image'. Pass -RunWslCrossCompile, or -CacheDir with a finished ARM64 cache. No zip was created."
        }
    }

    if (-not [string]::IsNullOrWhiteSpace($PgoProfile) -and (Test-Path -LiteralPath $PgoProfile)) {
        $destPgo = Join-Path $staging "obs_pgo.txt"
        Copy-Item -LiteralPath $PgoProfile -Destination $destPgo
        $fileHashes["obs_pgo.txt"] = (Get-FileHash -LiteralPath $destPgo -Algorithm SHA256).Hash.ToLowerInvariant()
        Write-Host "  [OK] Included PGO profile obs_pgo.txt."
    }

    $manifest = [ordered]@{
        format = 1
        created_utc = (Get-Date).ToUniversalTime().ToString("yyyy-MM-ddTHH:mm:ssZ")
        translator_fingerprint = "openbros-llvm18-arm64-v$translatorVersion"
        source_binaries = $sourceHashes
        files = $fileHashes
    }
    $manifestPath = Join-Path $staging "manifest.json"
    # Not Set-Content: Windows PowerShell 5.1 would add a byte order mark that JSON readers reject.
    [System.IO.File]::WriteAllText($manifestPath, ($manifest | ConvertTo-Json -Depth 5))

    if (Test-Path -LiteralPath $OutZip) { Remove-Item -LiteralPath $OutZip -Force }
    Compress-Archive -Path (Join-Path $staging "*") -DestinationPath $OutZip -CompressionLevel Optimal
    Write-Host "== DONE: Created $OutZip =="
} finally {
    if (Test-Path -LiteralPath $staging) {
        Remove-Item -LiteralPath $staging -Recurse -Force
    }
}
