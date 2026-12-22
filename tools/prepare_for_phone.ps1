<#
.SYNOPSIS
  PC-side Battle Brothers ARM64 preparation script for OpenBros (`openbros-prepared.zip`).
  Hashes all 3 DRM-free GOG binaries (`BattleBrothers.exe`, `msvcp140.dll`, `vcruntime140.dll`),
  rejects SteamStub/encrypted binaries, generates `manifest.json` with SHA-256 digests for every
  compiled ARM64 `.so` + `.key` + optional `obs_pgo.txt`, and packages `openbros-prepared.zip`.

.EXAMPLE
  .\tools\prepare_for_phone.ps1 -GameDir "C:\GOG Games\Battle Brothers" -CacheDir ".\arm64_cache" -OutZip ".\openbros-prepared.zip"
#>
param(
    [Parameter(Mandatory = $true)]
    [string]$GameDir,
    [string]$CacheDir = "",
    [string]$OutZip = "",
    [string]$PgoProfile = "",
    [string]$TranslatorFingerprint = "openbros-llvm18-arm64-v1",
    [switch]$RunWslCrossCompile,
    [ValidateRange(0, 2)]
    [int]$OptLevel = 1
)

Set-StrictMode -Version Latest
$ErrorActionPreference = "Stop"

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

# Verify BattleBrothers.exe is NOT SteamStub/DRM-packed using M0 audit tool if Python is present.
$auditScript = Join-Path $PSScriptRoot "audit_bb_pe32.py"
$bbExe = Join-Path $win32Dir "BattleBrothers.exe"
if ((Get-Command python -ErrorAction SilentlyContinue) -and (Test-Path -LiteralPath $auditScript)) {
    $auditOut = Join-Path ([System.IO.Path]::GetTempPath()) ("openbros_audit_" + [System.Guid]::NewGuid().ToString("N") + ".json")
    try {
        & python $auditScript $bbExe --json $auditOut | Out-Null
        if ($LASTEXITCODE -ne 0 -or -not (Test-Path -LiteralPath $auditOut)) {
            throw "PE32 audit failed on $bbExe — ensure this is a genuine DRM-free GOG Battle Brothers install."
        }
        $parsed = (Get-Content -LiteralPath $auditOut -Raw) | ConvertFrom-Json
        $hasBind = $false
        if ($parsed.PSObject.Properties["has_bind_section"]) {
            $hasBind = [bool]$parsed.has_bind_section
        }
        if ($hasBind) {
            throw "Refused SteamStub/DRM-packed BattleBrothers.exe (.bind section detected). OpenBros requires DRM-free GOG Battle Brothers."
        }
        Write-Host "  [OK] Confirmed DRM-free PE32 (no .bind section)."
    } finally {
        if (Test-Path -LiteralPath $auditOut) { Remove-Item -LiteralPath $auditOut -Force }
    }
}

if ([string]::IsNullOrWhiteSpace($OutZip)) {
    $OutZip = Join-Path $GameDir "openbros-prepared.zip"
}

$staging = Join-Path ([System.IO.Path]::GetTempPath()) ("openbros_prep_" + [System.Guid]::NewGuid().ToString("N"))
New-Item -ItemType Directory -Path $staging -Force | Out-Null

try {
    if ($RunWslCrossCompile) {
        if ([string]::IsNullOrWhiteSpace($CacheDir)) {
            $CacheDir = Join-Path $staging "wsl_arm64_out"
        }
        New-Item -ItemType Directory -Path $CacheDir -Force | Out-Null
        $wslGameDir = (& wsl -e wslpath -a $GameDir).Trim()
        $wslCacheDir = (& wsl -e wslpath -a $CacheDir).Trim()
        Write-Host "== Running WSL ARM64 cross-compiler (opt=O$OptLevel) =="
        & wsl -e /root/openbros/build-recomp/m2_headless_boot $wslGameDir --cache $wslCacheDir --opt $OptLevel --target arm64
        if ($LASTEXITCODE -ne 0) {
            throw "WSL ARM64 cross-compilation failed (exit code $LASTEXITCODE)."
        }
    }

    $fileHashes = [ordered]@{}
    if (-not [string]::IsNullOrWhiteSpace($CacheDir) -and (Test-Path -LiteralPath $CacheDir)) {
        $parts = @(Get-ChildItem -LiteralPath $CacheDir -File | Where-Object {
            $_.Name -match '^(batch_(bb|msvcp140|vcruntime140)_O\d+_\d+\.so|(bb_exe|msvcp140|vcruntime140)_(w|hot_)\d+\.(so|key))$'
        } | Sort-Object Name)
        foreach ($p in $parts) {
            Copy-Item -LiteralPath $p.FullName -Destination (Join-Path $staging $p.Name)
            $fileHashes[$p.Name] = (Get-FileHash -LiteralPath $p.FullName -Algorithm SHA256).Hash.ToLowerInvariant()
        }
        Write-Host ("  [OK] Staged {0} compiled ARM64 cache file(s)." -f $parts.Count)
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
        translator_fingerprint = $TranslatorFingerprint
        source_binaries = $sourceHashes
        files = $fileHashes
    }
    $manifestPath = Join-Path $staging "manifest.json"
    ($manifest | ConvertTo-Json -Depth 5) | Set-Content -LiteralPath $manifestPath -Encoding UTF8

    if (Test-Path -LiteralPath $OutZip) { Remove-Item -LiteralPath $OutZip -Force }
    Compress-Archive -Path (Join-Path $staging "*") -DestinationPath $OutZip -CompressionLevel Optimal
    Write-Host "== DONE: Created $OutZip =="
} finally {
    if (Test-Path -LiteralPath $staging) {
        Remove-Item -LiteralPath $staging -Recurse -Force
    }
}
