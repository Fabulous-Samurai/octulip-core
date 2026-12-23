<#
.SYNOPSIS
    SonarCloud kalite kapisi, metrik ve kritik bulgularini salt-okunur ozetler.
.DESCRIPTION
    Kimlik dogrulama icin yalnizca $env:SONAR_TOKEN ortam degiskenini kullanir.
    Yalnizca GET istekleri atar; hicbir veriyi degistirmez ve token'i ekrana basmaz.
.EXAMPLE
    .\tools\fetch_sonar.ps1
.EXAMPLE
    .\tools\fetch_sonar.ps1 -ProjectKey "Fabulous-Samurai_octulip-core"
#>
[CmdletBinding()]
param(
    [string]$ProjectKey = "Fabulous-Samurai_octulip-core",
    [string]$Organization = "Fabulous-Samurai"
)

$ErrorActionPreference = "Stop"
[Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12

$token = $env:SONAR_TOKEN
if ([string]::IsNullOrWhiteSpace($token)) {
    Write-Host "HATA: SONAR_TOKEN ortam degiskeni tanimli degil." -ForegroundColor Red
    exit 1
}

$baseUri = "https://sonarcloud.io"
$headers = @{
    Authorization = "Bearer $token"
    Accept        = "application/json"
}
$encodedKey = [uri]::EscapeDataString($ProjectKey)
$encodedOrg = [uri]::EscapeDataString($Organization)
$metricKeys = "alert_status,bugs,vulnerabilities,code_smells"

function Invoke-SonarGet([string]$Path) {
    try {
        Invoke-RestMethod -Uri "$baseUri$Path" -Headers $headers -Method Get -TimeoutSec 30
    } catch {
        $status = $null
        if ($_.Exception.Response) {
            $status = [int]$_.Exception.Response.StatusCode
        }
        if ($status) {
            throw "SonarCloud istegi basarisiz (HTTP $status): $Path"
        }
        throw "SonarCloud istegi basarisiz: $Path"
    }
}

try {
    $measuresResp = Invoke-SonarGet "/api/measures/component?component=$encodedKey&metricKeys=$metricKeys&organization=$encodedOrg"
} catch {
    Write-Host "HATA: $($_.Exception.Message)" -ForegroundColor Red
    exit 1
}

$measureMap = @{}
foreach ($m in @($measuresResp.component.measures)) {
    $measureMap[$m.metric] = $m.value
}

function Get-MeasureValue([string]$Name) {
    if ($measureMap.ContainsKey($Name)) { return [string]$measureMap[$Name] }
    return "N/A"
}

$alertStatus = Get-MeasureValue "alert_status"
$alertColor = if ($alertStatus -eq "OK") { "Green" } elseif ($alertStatus -eq "ERROR") { "Red" } else { "Yellow" }

Write-Host "=== SonarCloud Ozeti: $ProjectKey ===" -ForegroundColor Cyan
Write-Host "Quality Gate : $alertStatus" -ForegroundColor $alertColor
Write-Host "Bugs         : $(Get-MeasureValue 'bugs')"
Write-Host "Vulnerabilities: $(Get-MeasureValue 'vulnerabilities')"
Write-Host "Code Smells  : $(Get-MeasureValue 'code_smells')"

$issues = @()
$page = 1
$pageSize = 100
do {
    try {
        $issuesResp = Invoke-SonarGet "/api/issues/search?componentKeys=$encodedKey&organization=$encodedOrg&severities=BLOCKER,CRITICAL&resolved=false&ps=$pageSize&p=$page"
    } catch {
        Write-Host "HATA: $($_.Exception.Message)" -ForegroundColor Red
        exit 1
    }
    $batch = @($issuesResp.issues)
    $issues += $batch
    $total = [int]$issuesResp.total
    $page++
} while ($batch.Count -gt 0 -and $issues.Count -lt $total)

Write-Host ""
Write-Host "Kritik Bulgular (BLOCKER/CRITICAL, resolved=false): $($issues.Count) / $total" -ForegroundColor Yellow
if ($issues.Count -eq 0) {
    Write-Host "  Kritik bulgu yok." -ForegroundColor Green
} else {
    foreach ($issue in $issues) {
        $severity = [string]$issue.severity
        $rule = [string]$issue.rule
        $component = ([string]$issue.component) -replace '^[^:]+:', ''
        $line = if ($issue.line) { ":$($issue.line)" } else { "" }
        $message = ([string]$issue.message) -replace '\s+', ' '
        if ($message.Length -gt 160) { $message = $message.Substring(0, 160) + "..." }
        $color = if ($severity -eq "BLOCKER") { "Red" } else { "Yellow" }
        Write-Host "  [$severity] $rule $component$line - $message" -ForegroundColor $color
    }
}
