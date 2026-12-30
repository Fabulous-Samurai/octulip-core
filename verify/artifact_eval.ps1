<#
.SYNOPSIS
    Octulip Core — Single-Command 4-Stage Reproducible Artifact Evaluation (Windows 11 + WSL2).

.DESCRIPTION
    Executes all four verification stages strictly sequentially (never running Windows and WSL2
    workloads concurrently, respecting AGENTS.md CPU anti-starvation rules) with 0 skips allowed:
      Stage 1 (WSL2 nice -n 10) : Lean 4 core proofs (verify/lean4/, 0 sorry/axiom/admit)
      Stage 2 (Windows JDK)     : TLA+ / TLC2 (6 positive specs exit 0 + ChaseLevBuggy exit 12)
      Stage 3 (WSL2 nice -n 10) : GenMC RC11 (genmc_seqlock, genmc_spsc, genmc_chase_lev)
      Stage 4 (Windows Native)  : MuJoCo 4.1.0 headless (--steps=2000, scenario 0 & 2, 0 Octulip drops/misses)
#>
$ErrorActionPreference = 'Stop'

$ScriptDir = $PSScriptRoot
$RepoRoot = (Resolve-Path (Join-Path $ScriptDir "..")).Path

function Convert-ToWslPath([string]$WinPath) {
    $full = [System.IO.Path]::GetFullPath($WinPath)
    if ($full -match '^([A-Za-z]):\\(.*)$') {
        $drive = $Matches[1].ToLowerInvariant()
        $rest = $Matches[2] -replace '\\', '/'
        return "/mnt/$drive/$rest"
    }
    throw "Cannot convert path '$WinPath' to WSL path."
}

$WslRepoRoot = Convert-ToWslPath $RepoRoot
$TempWorkDir = Join-Path $env:TEMP ("octulip_artifact_eval_" + [System.Guid]::NewGuid().ToString("N").Substring(0, 8))
$TlaCacheDir = Join-Path $env:TEMP "octulip_tla"
New-Item -ItemType Directory -Path $TempWorkDir -Force | Out-Null
New-Item -ItemType Directory -Path $TlaCacheDir -Force | Out-Null

$Results = [ordered]@{
    "Stage 1 (Lean 4 Proofs)"    = "FAIL"
    "Stage 2 (TLA+ / TLC2)"      = "FAIL"
    "Stage 3 (GenMC RC11)"       = "FAIL"
    "Stage 4 (MuJoCo Headless)"  = "FAIL"
}

try {
    Write-Host "=== Octulip Artifact Evaluation (Windows + WSL2, sequential, 0 skips) ===" -ForegroundColor Cyan
    Write-Host "Repo root: $RepoRoot"

    # ------------------------------------------------------------------------
    # Stage 1: Lean 4 Core Proofs (WSL2 nice -n 10)
    # ------------------------------------------------------------------------
    Write-Host "`n>>> [Stage 1/4] Lean 4 Core Proofs (WSL2 Debian, nice -n 10)" -ForegroundColor Yellow
    $leanCmd = "set -euo pipefail; export PATH=`"`$HOME/.elan/bin:`$PATH`"; cd '$WslRepoRoot/verify/lean4'; nice -n 10 lake build; if grep -rnE '\b(sorry|axiom|admit)\b' OctulipCore/; then echo 'ERROR: sorry/axiom/admit found' >&2; exit 1; fi"
    & wsl -d Debian bash -lc $leanCmd
    if ($LASTEXITCODE -ne 0) {
        throw "Stage 1 (Lean 4) failed with exit code $LASTEXITCODE"
    }
    $Results["Stage 1 (Lean 4 Proofs)"] = "PASS (0 sorry/axiom)"

    # ------------------------------------------------------------------------
    # Stage 2: TLA+ / TLC2 Model Checking (Windows JDK java.exe)
    # ------------------------------------------------------------------------
    Write-Host "`n>>> [Stage 2/4] TLA+ / TLC2 Model Checking (Windows JDK)" -ForegroundColor Yellow
    $JavaCmd = Get-Command java.exe -ErrorAction SilentlyContinue
    if (-not $JavaCmd) {
        throw "java.exe not found in PATH."
    }

    $ExpectedSha256 = "936A262061C914694DFD669A543BE24573C45D5AA0FF20A8B96B23D01E050E88"
    $TlaJar = Join-Path $TlaCacheDir "tla2tools.jar"
    if (-not (Test-Path $TlaJar)) {
        Write-Host "Downloading tla2tools.jar v1.7.4 to $TlaJar ..."
        Invoke-WebRequest -Uri "https://github.com/tlaplus/tlaplus/releases/download/v1.7.4/tla2tools.jar" -OutFile $TlaJar
    }
    $ActualSha256 = (Get-FileHash -Path $TlaJar -Algorithm SHA256).Hash.ToUpperInvariant()
    if ($ActualSha256 -ne $ExpectedSha256) {
        Remove-Item -LiteralPath $TlaJar -Force -ErrorAction SilentlyContinue
        throw "SHA-256 mismatch for tla2tools.jar: expected $ExpectedSha256, got $ActualSha256"
    }

    $SpecsDir = Join-Path $RepoRoot "specs"
    $PositiveSpecs = @(
        @{ Name = "OctulipSupervisor"; Cfg = "OctulipSupervisor.cfg"; Tla = "OctulipSupervisor.tla" },
        @{ Name = "OctulipProtocol";   Cfg = "OctulipProtocol.cfg";   Tla = "OctulipProtocol.tla" },
        @{ Name = "FractalPingPong";   Cfg = "FractalPingPong.cfg";   Tla = "FractalPingPong.tla" },
        @{ Name = "AtomicOrbitModel";  Cfg = "AtomicOrbitModel.cfg";  Tla = "AtomicOrbitModel.tla" },
        @{ Name = "HannibalBarca";     Cfg = "HannibalBarca.cfg";     Tla = "HannibalBarca.tla" },
        @{ Name = "ChaseLevDeque";     Cfg = "ChaseLev.cfg";          Tla = "ChaseLevDeque.tla" }
    )

    Push-Location $SpecsDir
    try {
        foreach ($spec in $PositiveSpecs) {
            Write-Host "  [TLC2 PASS expected] $($spec.Name)"
            $metaDir = Join-Path $TempWorkDir ("tlc_" + $spec.Name)
            & $JavaCmd.Source -XX:+UseParallelGC -cp $TlaJar tlc2.TLC `
                -workers auto -cleanup -metadir $metaDir `
                -config $spec.Cfg $spec.Tla
            if ($LASTEXITCODE -ne 0) {
                throw "TLC2 failed on $($spec.Name) with exit code $LASTEXITCODE"
            }
            if (Test-Path $metaDir) {
                Remove-Item -LiteralPath $metaDir -Recurse -Force -ErrorAction SilentlyContinue
            }
        }

        Write-Host "  [TLC2 NEGATIVE CONTROL expected exit 12] ChaseLevBuggy"
        $buggyMeta = Join-Path $TempWorkDir "tlc_ChaseLevBuggy"
        $buggyLog = Join-Path $TempWorkDir "tlc_ChaseLevBuggy.log"
        $buggyErr = Join-Path $TempWorkDir "tlc_ChaseLevBuggy.err.log"
        $proc = Start-Process -FilePath $JavaCmd.Source `
            -ArgumentList @("-XX:+UseParallelGC", "-cp", $TlaJar, "tlc2.TLC", "-workers", "auto", "-cleanup", "-metadir", $buggyMeta, "-config", "ChaseLevBuggy.cfg", "ChaseLevBuggy.tla") `
            -WorkingDirectory $SpecsDir `
            -NoNewWindow -Wait -PassThru `
            -RedirectStandardOutput $buggyLog -RedirectStandardError $buggyErr
        $buggyOut = ""
        if (Test-Path $buggyLog) { $buggyOut += (Get-Content -Raw $buggyLog) }
        if (Test-Path $buggyErr) { $buggyOut += "`n" + (Get-Content -Raw $buggyErr) }
        Write-Host $buggyOut
        if ($proc.ExitCode -ne 12) {
            throw "ChaseLevBuggy exited with $($proc.ExitCode) (expected 12)"
        }
        if ($buggyOut -notmatch "Invariant UniqueHandover is violated") {
            throw "ChaseLevBuggy did not report 'Invariant UniqueHandover is violated'"
        }
        if (Test-Path $buggyMeta) {
            Remove-Item -LiteralPath $buggyMeta -Recurse -Force -ErrorAction SilentlyContinue
        }
    } finally {
        Pop-Location
    }
    $Results["Stage 2 (TLA+ / TLC2)"] = "PASS (6 pos + 1 neg)"

    # ------------------------------------------------------------------------
    # Stage 3: GenMC RC11 Verification (WSL2 nice -n 10)
    # ------------------------------------------------------------------------
    Write-Host "`n>>> [Stage 3/4] GenMC RC11 Verification (WSL2 Debian, nice -n 10)" -ForegroundColor Yellow
    $genmcCmd = "set -euo pipefail; export PATH=`"`$HOME/genmc/build/bin:`$PATH`"; cd '$WslRepoRoot'; genmc --version; nice -n 10 genmc -rc11 -- verify/genmc_seqlock.cpp; nice -n 10 genmc -rc11 -- verify/genmc_spsc.cpp; nice -n 10 genmc -rc11 -- verify/genmc_chase_lev.cpp"
    & wsl -d Debian bash -lc $genmcCmd
    if ($LASTEXITCODE -ne 0) {
        throw "Stage 3 (GenMC RC11) failed with exit code $LASTEXITCODE"
    }
    $Results["Stage 3 (GenMC RC11)"] = "PASS (3 RC11 models)"

    # ------------------------------------------------------------------------
    # Stage 4: MuJoCo 4.1.0 Headless Benchmark (Windows Native)
    # ------------------------------------------------------------------------
    Write-Host "`n>>> [Stage 4/4] MuJoCo 4.1.0 Headless Benchmark (Windows Native)" -ForegroundColor Yellow
    $MujocoExe = if ($env:OCTULIP_MUJOCO_BIN) {
        $env:OCTULIP_MUJOCO_BIN
    } else {
        Join-Path $RepoRoot "benchmarks\sector_branch\build\octulip_mujoco_race_server.exe"
    }
    if (-not (Test-Path $MujocoExe)) {
        throw "MuJoCo headless binary not found at '$MujocoExe' (0 skips allowed)."
    }
    $XmlPath = Join-Path $RepoRoot "benchmarks\sector_branch\assets\x2_sim.xml"
    if (-not (Test-Path $XmlPath)) {
        throw "MuJoCo model XML not found at '$XmlPath'."
    }

    function Invoke-MujocoCheck([int]$ScenarioId, [string]$CsvName) {
        $csvOut = Join-Path $TempWorkDir $CsvName
        & $MujocoExe --xml $XmlPath --headless --steps=2000 "--scenario=$ScenarioId" "--csv=$csvOut"
        if ($LASTEXITCODE -ne 0) {
            throw "octulip_mujoco_race_server.exe failed on scenario=$ScenarioId (exit $LASTEXITCODE)"
        }
        if (-not (Test-Path $csvOut) -or ((Get-Item $csvOut).Length -le 0)) {
            throw "MuJoCo CSV output missing or empty: $csvOut"
        }
        $rows = Import-Csv -Path $csvOut
        $octRow = $rows | Where-Object { $_.stack -eq "Octulip_Core_TMA" } | Select-Object -First 1
        if (-not $octRow) {
            throw "Octulip_Core_TMA row missing in $csvOut"
        }
        if ([int]$octRow.steps -ne 2000) {
            throw "Expected 2000 steps in $csvOut, got $($octRow.steps)"
        }
        if ([int]$octRow.missed_deadlines -ne 0) {
            throw "Octulip_Core_TMA reported missed_deadlines=$($octRow.missed_deadlines) in $csvOut (expected 0)"
        }
        if ([int]$octRow.dropped_telemetry -ne 0) {
            throw "Octulip_Core_TMA reported dropped_telemetry=$($octRow.dropped_telemetry) in $csvOut (expected 0)"
        }
    }

    Invoke-MujocoCheck -ScenarioId 0 -CsvName "slalom.csv"
    Invoke-MujocoCheck -ScenarioId 2 -CsvName "storm.csv"
    $Results["Stage 4 (MuJoCo Headless)"] = "PASS (slalom + storm)"

    Write-Host "`n============================================================" -ForegroundColor Green
    Write-Host " Octulip Artifact Evaluation Summary (0 Skips)" -ForegroundColor Green
    Write-Host "============================================================" -ForegroundColor Green
    foreach ($k in $Results.Keys) {
        Write-Host ("  {0,-28} : {1}" -f $k, $Results[$k]) -ForegroundColor Green
    }
    Write-Host "============================================================" -ForegroundColor Green
    exit 0
} finally {
    if (Test-Path $TempWorkDir) {
        Remove-Item -LiteralPath $TempWorkDir -Recurse -Force -ErrorAction SilentlyContinue
    }
}
