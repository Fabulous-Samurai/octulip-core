<#
.SYNOPSIS
    Stage a single-command reproducible Zenodo / Academic Artifact package for Octulip Core.

.DESCRIPTION
    Builds:
      - dist/octulip-v<Version>-artifact/
      - dist/octulip-v<Version>-artifact.tar.gz
      - dist/octulip-v<Version>-artifact.tar.gz.sha256
    strictly from allowlisted open-core files, asserts ZERO private leaks
    (ZERO_PRIVATE_LEAKS_OK), generates internal SHA256SUMS.txt, and checks
    $env:ZENODO_TOKEN without performing any external upload.

.EXAMPLE
    powershell.exe -NoProfile -ExecutionPolicy Bypass -File .\packaging\artifact\stage_zenodo_artifact.ps1
#>
param(
    [string]$Version = "2.4.2",
    [string]$OutputDir = "",
    [string]$LicensePath = "",
    [switch]$SkipArchive
)

$ErrorActionPreference = 'Stop'

$ScriptDir = $PSScriptRoot
$RepoRoot = (Resolve-Path (Join-Path $ScriptDir "..\..")).Path
if ([string]::IsNullOrWhiteSpace($OutputDir)) {
    $OutputDir = Join-Path $RepoRoot "dist"
}

$ArtifactName = "octulip-v$Version-artifact"
$StageDir = Join-Path $OutputDir $ArtifactName
$TarPath = Join-Path $OutputDir "$ArtifactName.tar.gz"
$TarShaPath = "$TarPath.sha256"

$AllowedTopLevelFiles = @(
    "CMakeLists.txt",
    "README.md",
    "CHANGELOG.md",
    "CONTRIBUTING.md",
    "CODE_OF_CONDUCT.md",
    "SECURITY.md",
    "RELEASE_NOTES_v2.4.0.md",
    "RELEASE_NOTES_v2.4.1.md",
    "RELEASE_NOTES_v2.4.2.md",
    ".gitignore",
    "LICENSE",
    "CLA.md",
    "COMMERCIAL_LICENSE.md"
)

$AllowedDirs = @(
    "include",
    "c_api",
    "core",
    "protocol",
    "runtime",
    "storage",
    "supervisor",
    "backend",
    "ecs",
    "simd",
    "security",
    "specs",
    "verify",
    "tests",
    "examples",
    "docs",
    "cmake",
    "packaging",
    "benchmarks"
)

$ExcludedDirs = @(
    ".git",
    "__pycache__",
    "build",
    "build-*",
    "build_*",
    ".lake",
    "mujoco",
    "states",
    "dist",
    "Testing"
)

$ExcludedFiles = @(
    "status_report_*.typ",
    "status_report_*.pdf",
    "*_TTrace_*.bin",
    "*_TTrace_*.tla",
    "*.tla.bak",
    "tla2tools.jar",
    "license_manager.hpp",
    "ed25519*",
    "octulip_ai.cpp",
    "octulip_ai.h",
    "bach_cli.cpp",
    "mamba_cpp_cli.cpp",
    "rwkv7_ide_server.cpp",
    "octulip_full_showcase.cpp",
    "test_bach_engine.cpp",
    "test_bandit.cpp",
    "test_maestro_petri.cpp",
    "test_mamba_hf_engine.cpp",
    "test_rwkv7_engine.cpp",
    "test_atomic_supervisor.cpp",
    "test_sentinel_tcell.cpp",
    "test_gpu_dispatch.cpp",
    "test_sprint10_ai.cpp",
    "test_octulip_industrial_suite.cpp",
    "test_model_file_security.cpp",
    "test_http_server_security.cpp",
    "test_ws_bridge_security.cpp",
    "test_cli_capi_security.cpp",
    "test_license_lifecycle.cpp",
    "fuzz_model_loaders.cpp",
    "test_python_tools_security.py",
    "private-extensions.yml",
    "ros2-stackc-bench.yml",
    "sonar-private.properties",
    "octulip_keygen.cpp",
    "generated-keys-*",
    "*.symphony",
    "*.hdr",
    "*.pyc",
    "*.sqlite",
    "*.duckdb",
    "*.db"
)

$ForbiddenPatterns = @(
    "^extensions(/|$)",
    "^paper(/|$)",
    "^ue5(/|$)",
    "^tools(/|$)",
    "^ai(/|$)",
    "^colony(/|$)",
    "^gpu(/|$)",
    "^AGENTS\.md$",
    "^TASKS\.md$",
    "^docs/status_report_",
    "^security/license_manager\.hpp$",
    "^security/ed25519_v2\.hpp$",
    "^c_api/octulip_ai\.(cpp|h)$",
    "^examples/(bach_cli|mamba_cpp_cli|rwkv7_ide_server)\.cpp$",
    "^benchmarks/octulip_full_showcase\.cpp$",
    "^tests/(test_bach_engine|test_bandit|test_maestro_petri|test_mamba_hf_engine|test_rwkv7_engine|test_atomic_supervisor|test_sentinel_tcell|test_gpu_dispatch|test_sprint10_ai|test_octulip_industrial_suite|test_model_file_security|test_http_server_security|test_ws_bridge_security|test_cli_capi_security|test_license_lifecycle|fuzz_model_loaders)\.cpp$",
    "^tests/test_python_tools_security\.py$",
    "^\.github/workflows/(private-extensions|ros2-stackc-bench)\.yml$",
    "^sonar-private\.properties$",
    "^specs/tla2tools\.jar$",
    "^specs/.*_TTrace_",
    "^specs/states(/|$)",
    "(^|/)\.lake/",
    "(^|/)__pycache__/",
    "^benchmarks/sector_branch/mujoco(/|$)",
    "(^|/)(build|build-[^/]+|build_[^/]+|dist)/",
    "generated-keys-",
    "\.(symphony|hdr|pyc)$"
)

$Utf8NoBom = New-Object System.Text.UTF8Encoding($false)

Write-Host "=== Staging Octulip Core v$Version Zenodo / Academic Artifact ===" -ForegroundColor Cyan
Write-Host "Repo root : $RepoRoot"
Write-Host "Stage dir : $StageDir"
if ($env:ZENODO_TOKEN) {
    Write-Host "ZENODO_TOKEN: set (staging locally only; external deposit disabled)" -ForegroundColor Yellow
} else {
    Write-Host "ZENODO_TOKEN: not set (staging locally only)" -ForegroundColor DarkGray
}

New-Item -ItemType Directory -Path $OutputDir -Force | Out-Null
if (Test-Path -LiteralPath $StageDir) {
    Remove-Item -LiteralPath $StageDir -Recurse -Force
}
if (Test-Path -LiteralPath $TarPath) {
    Remove-Item -LiteralPath $TarPath -Force
}
if (Test-Path -LiteralPath $TarShaPath) {
    Remove-Item -LiteralPath $TarShaPath -Force
}
New-Item -ItemType Directory -Path $StageDir -Force | Out-Null

# 1. Copy allowlisted top-level files
foreach ($file in $AllowedTopLevelFiles) {
    $src = Join-Path $RepoRoot $file
    if (Test-Path -LiteralPath $src -PathType Leaf) {
        Copy-Item -LiteralPath $src -Destination (Join-Path $StageDir $file) -Force
    }
}

# 1b. Resolve and copy LICENSE (required in artifact root)
$ResolvedLicense = $null
if (-not [string]::IsNullOrWhiteSpace($LicensePath)) {
    if (-not (Test-Path -LiteralPath $LicensePath -PathType Leaf)) {
        throw "Specified -LicensePath not found: $LicensePath"
    }
    $ResolvedLicense = (Resolve-Path -LiteralPath $LicensePath).Path
} elseif (-not [string]::IsNullOrWhiteSpace($env:OCTULIP_LICENSE_FILE)) {
    if (-not (Test-Path -LiteralPath $env:OCTULIP_LICENSE_FILE -PathType Leaf)) {
        throw "OCTULIP_LICENSE_FILE not found: $($env:OCTULIP_LICENSE_FILE)"
    }
    $ResolvedLicense = (Resolve-Path -LiteralPath $env:OCTULIP_LICENSE_FILE).Path
} else {
    foreach ($cand in @(
        (Join-Path $RepoRoot "LICENSE"),
        (Join-Path $RepoRoot "dist\octulip-core-example\LICENSE")
    )) {
        if (Test-Path -LiteralPath $cand -PathType Leaf) {
            $ResolvedLicense = (Resolve-Path -LiteralPath $cand).Path
            break
        }
    }
}
if (-not $ResolvedLicense) {
    throw "Required LICENSE file not found (checked -LicensePath, OCTULIP_LICENSE_FILE, '$RepoRoot\LICENSE', and '$RepoRoot\dist\octulip-core-example\LICENSE')."
}
Copy-Item -LiteralPath $ResolvedLicense -Destination (Join-Path $StageDir "LICENSE") -Force
Write-Host "LICENSE   : $ResolvedLicense"

# 2. Mirror allowlisted directories excluding private/build/cache files
foreach ($dir in $AllowedDirs) {
    $src = Join-Path $RepoRoot $dir
    if (-not (Test-Path -LiteralPath $src -PathType Container)) {
        Write-Warning "Skipping missing allowlisted directory: $dir"
        continue
    }
    $dst = Join-Path $StageDir $dir
    $robocopyArgs = @($src, $dst, "/MIR", "/XD") + $ExcludedDirs + @("/XF") + $ExcludedFiles + @("/NFL", "/NDL", "/NJH", "/NJS", "/NC", "/NS")
    $null = & robocopy @robocopyArgs
    if ($LASTEXITCODE -ge 8) {
        throw "robocopy failed for '$dir' with exit code $LASTEXITCODE"
    }
}

# 3. Copy artifact metadata/documentation to root of staged package
foreach ($meta in @("ARTIFACT_README.md", "CITATION.cff", "zenodo.json")) {
    $src = Join-Path $ScriptDir $meta
    if (-not (Test-Path -LiteralPath $src -PathType Leaf)) {
        throw "Missing required artifact metadata file: $src"
    }
    Copy-Item -LiteralPath $src -Destination (Join-Path $StageDir $meta) -Force
}

# 4. Enforce LF line endings on staged shell scripts
Get-ChildItem -LiteralPath $StageDir -Recurse -File -Filter "*.sh" | ForEach-Object {
    $raw = [System.IO.File]::ReadAllText($_.FullName, $Utf8NoBom)
    $lf = $raw -replace "`r`n", "`n"
    [System.IO.File]::WriteAllText($_.FullName, $lf, $Utf8NoBom)
}

# 5. Assert required open-core/artifact files exist & ZERO private leaks
$RequiredFiles = @(
    "CMakeLists.txt",
    "LICENSE",
    "README.md",
    "ARTIFACT_README.md",
    "CITATION.cff",
    "zenodo.json",
    "verify/artifact_eval.sh",
    "verify/artifact_eval.ps1",
    "security/hardened_codec.hpp"
)
foreach ($req in $RequiredFiles) {
    $p = Join-Path $StageDir ($req -replace '/', [System.IO.Path]::DirectorySeparatorChar)
    if (-not (Test-Path -LiteralPath $p -PathType Leaf)) {
        throw "Missing required staged file: $req"
    }
}

$ResolvedStage = (Resolve-Path -LiteralPath $StageDir).Path.TrimEnd('\', '/')
$StagePrefix = $ResolvedStage + [System.IO.Path]::DirectorySeparatorChar

$StagedFiles = Get-ChildItem -LiteralPath $ResolvedStage -Recurse -File -Force | ForEach-Object {
    if (-not $_.FullName.StartsWith($StagePrefix, [System.StringComparison]::OrdinalIgnoreCase)) {
        throw "Staged path '$($_.FullName)' escaped stage root '$ResolvedStage'."
    }
    [PSCustomObject]@{
        FullPath = $_.FullName
        RelPath  = ($_.FullName.Substring($StagePrefix.Length) -replace '\\', '/')
    }
} | Sort-Object -Property @{ Expression = { $_.RelPath } }

$Leaks = @()
foreach ($entry in $StagedFiles) {
    foreach ($pat in $ForbiddenPatterns) {
        if ($entry.RelPath -cmatch $pat) {
            $Leaks += $entry.RelPath
            break
        }
    }
}

if ($Leaks.Count -gt 0) {
    Write-Host "`n[ERROR] Private or forbidden files detected in staged artifact:" -ForegroundColor Red
    $Leaks | ForEach-Object { Write-Host "  $_" -ForegroundColor Red }
    exit 1
}
Write-Host "ZERO_PRIVATE_LEAKS_OK ($($StagedFiles.Count) staged files verified)" -ForegroundColor Green

# 6. Generate internal SHA256SUMS.txt (UTF-8 no BOM, LF)
$ShaLines = New-Object System.Collections.Generic.List[string]
foreach ($entry in ($StagedFiles | Where-Object { $_.RelPath -ne "SHA256SUMS.txt" })) {
    $hash = (Get-FileHash -LiteralPath $entry.FullPath -Algorithm SHA256).Hash.ToLowerInvariant()
    $ShaLines.Add("$hash  $($entry.RelPath)")
}
$ShaFile = Join-Path $ResolvedStage "SHA256SUMS.txt"
[System.IO.File]::WriteAllText($ShaFile, (($ShaLines -join "`n") + "`n"), $Utf8NoBom)
Write-Host "Generated $ShaFile ($($ShaLines.Count) entries)"

# 7. Package .tar.gz and .tar.gz.sha256
if (-not $SkipArchive) {
    $TarExe = Get-Command tar.exe -ErrorAction SilentlyContinue
    if (-not $TarExe) {
        $TarExe = Get-Command tar -ErrorAction SilentlyContinue
    }
    if (-not $TarExe) {
        throw "'tar' executable not found in PATH."
    }

    & $TarExe.Source -C $OutputDir -czf $TarPath $ArtifactName
    if ($LASTEXITCODE -ne 0) {
        throw "tar archive creation failed with exit code $LASTEXITCODE"
    }

    $TarHash = (Get-FileHash -LiteralPath $TarPath -Algorithm SHA256).Hash.ToLowerInvariant()
    $TarFileName = [System.IO.Path]::GetFileName($TarPath)
    [System.IO.File]::WriteAllText($TarShaPath, "$TarHash  $TarFileName`n", $Utf8NoBom)

    Write-Host "Archive   : $TarPath" -ForegroundColor Green
    Write-Host "SHA-256   : $TarHash" -ForegroundColor Green
    Write-Host "Checksum  : $TarShaPath" -ForegroundColor Green
}
