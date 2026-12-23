<#
.SYNOPSIS
    Octulip otonom opencode ajan orkestratörü (git worktree izoleli + WSL2 doğrulamalı).
.EXAMPLE
    .\tools\agent_runner.ps1 -MaxTasks 2 -Model "opencode/deepseek-v4.1-flash-free"
#>
param(
    [string]$Model = "opencode/deepseek-v4.1-flash-free",
    [string]$TasksFile = "TASKS.md",
    [int]$MaxTasks = 1,
    [switch]$SkipWslVerify,
    [switch]$KeepWorktree
)

$ErrorActionPreference = "Stop"
$RepoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path
Set-Location $RepoRoot

if (-not (Test-Path $TasksFile)) {
    throw "TASKS dosyasi bulunamadi: $TasksFile"
}

$WorktreeBase = Join-Path (Split-Path $RepoRoot -Parent) "octulip-worktrees"
if (-not (Test-Path $WorktreeBase)) {
    New-Item -ItemType Directory -Path $WorktreeBase | Out-Null
}

function Get-PendingTasks([string]$Path) {
    $lines = Get-Content -Path $Path -Encoding UTF8
    $tasks = @()
    foreach ($line in $lines) {
        if ($line -match '^\s*-\s*\[\s*\]\s*([a-zA-Z0-9_\-]+)\s*\|\s*(.+)$') {
            $tasks += [PSCustomObject]@{
                Id          = $Matches[1]
                Description = $Matches[2].Trim()
                RawLine     = $line
            }
        }
    }
    return $tasks
}

function Update-TaskStatus([string]$Path, [string]$TaskId, [string]$Mark) {
    $content = Get-Content -Path $Path -Encoding UTF8
    $updated = $content | ForEach-Object {
        if ($_ -match "^\s*-\s*\[\s*\]\s*$([regex]::Escape($TaskId))\s*\|") {
            $_ -replace '^\s*-\s*\[\s*\]', "- [$Mark]"
        } else {
            $_
        }
    }
    Set-Content -Path $Path -Value $updated -Encoding UTF8
}

$pending = Get-PendingTasks $TasksFile
if ($pending.Count -eq 0) {
    Write-Host "Bekleyen [ ] gorev yok." -ForegroundColor Yellow
    exit 0
}

$count = 0
foreach ($task in $pending) {
    if ($count -ge $MaxTasks) { break }
    $count++

    $branch = "agent/$($task.Id)"
    $wtPath = Join-Path $WorktreeBase $task.Id

    Write-Host "`n=== [$count/$MaxTasks] Gorev: $($task.Id) ===" -ForegroundColor Cyan
    Write-Host "Worktree: $wtPath (branch: $branch)"

    if (Test-Path $wtPath) {
        $prevEap = $ErrorActionPreference
        $ErrorActionPreference = "Continue"
        git worktree remove --force $wtPath 2>$null | Out-Null
        $ErrorActionPreference = $prevEap
    }
    $prevEap = $ErrorActionPreference
    $ErrorActionPreference = "Continue"
    git branch -D $branch 2>$null | Out-Null
    $ErrorActionPreference = $prevEap
    git worktree add -b $branch $wtPath HEAD

    $prompt = "Follow AGENTS.md strictly. Task ID: $($task.Id). $($task.Description) Keep diffs minimal. End your final line with 'DONE: $($task.Id)' or 'BLOCKED: $($task.Id) - <reason>'."

    Push-Location $wtPath
    try {
        # Windows pipe EOF takilmasini onlemek icin stdin kapali calistir
        $prevEap = $ErrorActionPreference
        $ErrorActionPreference = "Continue"
        $output = $null | opencode run -m $Model $prompt 2>&1 | Out-String
        $ErrorActionPreference = $prevEap
        Write-Host $output

        if ($output -match "BLOCKED:\s*$([regex]::Escape($task.Id))") {
            Write-Host "Gorev BLOKE oldu: $($task.Id)" -ForegroundColor Red
            Update-TaskStatus (Join-Path $RepoRoot $TasksFile) $task.Id "!"
            continue
        }

        if ($output -notmatch "DONE:\s*$([regex]::Escape($task.Id))") {
            Write-Host "UYARI: Ciktida DONE sinyali bulunamadi: $($task.Id)" -ForegroundColor Yellow
        }

        $status = git status --short
        if (-not $status) {
            Write-Host "Degisiklik yapilmadi: $($task.Id)" -ForegroundColor Yellow
            Update-TaskStatus (Join-Path $RepoRoot $TasksFile) $task.Id "x"
            continue
        }

        if (-not $SkipWslVerify) {
            Write-Host "WSL2 dogrulama calistiriliyor (build-tsan-linux)..." -ForegroundColor Cyan
            $wslPath = ($wtPath -replace '^([A-Za-z]):\\', '/mnt/$1/' -replace '\\', '/').ToLower()
            wsl -d Debian -- bash -lc "cd '$wslPath' && cmake --build build-tsan-linux --parallel && TSAN_OPTIONS=halt_on_error=1:second_deadlock_stack=1 ctest --test-dir build-tsan-linux -L fast --output-on-failure"
            if ($LASTEXITCODE -ne 0) {
                Write-Host "WSL2 dogrulama KALDI: $($task.Id)" -ForegroundColor Red
                Update-TaskStatus (Join-Path $RepoRoot $TasksFile) $task.Id "!"
                continue
            }
        }

        git add -A
        $safeDesc = ($task.Description -replace '"', "'").Trim()
        git commit -m "agent($($task.Id)): $safeDesc"
        Write-Host "BASARILI ve commit edildi: $branch" -ForegroundColor Green
        Update-TaskStatus (Join-Path $RepoRoot $TasksFile) $task.Id "x"
    }
    finally {
        Pop-Location
        if (-not $KeepWorktree) {
            $prevEap = $ErrorActionPreference
            $ErrorActionPreference = "Continue"
            git worktree remove --force $wtPath 2>$null | Out-Null
            $ErrorActionPreference = $prevEap
        }
    }
}

Write-Host "`nTamamlandi. Olusturulan branch'leri 'git branch --list agent/*' ile gorebilirsin." -ForegroundColor Cyan
