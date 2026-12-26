<#
.SYNOPSIS
  Verify a branch: the tip first, then every other commit; stop at the first RED.

.DESCRIPTION
  Phase 4 of the prep-pr skill.

    tip    native tests + verdict assert, harness tests, web tests, ESP32-S3 firmware build
    tests  every commit but the tip, oldest first: the same without the firmware build

  Harness and web tests run only on commits that have them. Logs are kept under .pio/verify/logs.
  Exit codes: 0 GREEN, 1 RED, 2 refused because the machine is on battery.

.PARAMETER Base
  Base ref. Default: origin/main.

.PARAMETER Stage
  all (default), tip or tests. Use one stage to resume after fixing a RED.

.PARAMETER From
  Start the history sweep at this commit (the untouched prefix keeps its verdict).

.PARAMETER AllowBattery
  Run even on battery.
#>
param(
    [string]$Base = 'origin/main',
    [ValidateSet('all', 'tip', 'tests')]
    [string]$Stage = 'all',
    [string]$From = '',
    [switch]$AllowBattery
)

$ErrorActionPreference = 'Continue'
$pio = "$env:USERPROFILE\.platformio\penv\Scripts\pio.exe"
$python = "$env:USERPROFILE\.platformio\penv\Scripts\python.exe"

# No BatteryStatus instance is a desktop. An unreadable state runs: a false refusal would block
# every run on a machine that cannot be on battery.
function Test-OnBattery {
    try {
        $batteries = @(Get-CimInstance -Namespace root\wmi -ClassName BatteryStatus -ErrorAction Stop)
    } catch {
        Write-Host "power state unreadable; assuming AC" -ForegroundColor Yellow
        return $false
    }
    return @($batteries | Where-Object { $_.PowerOnline -eq $false }).Count -gt 0
}

if (-not $AllowBattery -and (Test-OnBattery)) {
    Write-Host "on battery: the sweep is deferred (SKILL.md, 'On battery'). -AllowBattery overrides." -ForegroundColor Red
    exit 2
}

$repo = (& git rev-parse --show-toplevel).Trim()
Set-Location $repo

$dirty = @(git status --porcelain)
if ($dirty.Count -gt 0) {
    Write-Host "working tree is not clean - commit or stash first:" -ForegroundColor Red
    $dirty | Select-Object -First 10 | Out-Host
    exit 1
}

$startRef = (git rev-parse --abbrev-ref HEAD).Trim()
$tip = (git rev-parse HEAD).Trim()
if ($startRef -eq 'HEAD') { $startRef = $tip }

$range = if ($From) { "$From^..$tip" } else { "$Base..$tip" }
$commits = @(git rev-list --reverse $range)
if ($LASTEXITCODE -ne 0) {
    Write-Host "git rev-list failed for '$range' - check -Base/-From" -ForegroundColor Red
    exit 1
}
if ($commits.Count -eq 0) { Write-Host "no commits to verify"; exit 0 }

$logRoot = Join-Path $repo '.pio\verify\logs'
Remove-Item $logRoot -Recurse -Force -ErrorAction SilentlyContinue

# Runs one step, logging to <dir>\<name>.out/.err; returns the exit code.
function Invoke-Step([string]$Dir, [string]$Name, [scriptblock]$Command) {
    $out = Join-Path $Dir "$Name.out"
    $err = Join-Path $Dir "$Name.err"
    $global:LASTEXITCODE = 1  # stays 1 if the command is not found
    & $Command > $out 2> $err
    $code = $LASTEXITCODE
    if ($code -ne 0) {
        # The last stdout line of a --json-output run is the whole report: skip it.
        Get-Content $out, $err | Where-Object { -not $_.StartsWith('{') } | Select-Object -Last 20 | Out-Host
    }
    return $code
}

function Test-Commit([string]$Sha, [bool]$Firmware) {
    git checkout --quiet $Sha
    if ($LASTEXITCODE -ne 0) { Write-Host "checkout $Sha failed" -ForegroundColor Red; return $false }
    $dir = Join-Path $logRoot $Sha.Substring(0, 9)
    New-Item -ItemType Directory -Force -Path $dir | Out-Null

    $results = [ordered]@{}
    $results.native = Invoke-Step $dir 'native' { & $pio test -e native --json-output }
    # Every test/test_* directory is a program.
    $programs = @(Get-ChildItem (Join-Path $repo 'test') -Directory -Filter 'test_*' -ErrorAction SilentlyContinue |
        ForEach-Object { $_.Name })
    & powershell -NoProfile -ExecutionPolicy Bypass -File $script:verdict `
        -JsonPath (Join-Path $dir 'native.out') -Env native -ExpectedPrograms ($programs -join ',') | Out-Host
    if ($LASTEXITCODE -ne 0) { $results.native = 1 }

    if (Test-Path (Join-Path $repo 'tools\hardware-tests\test_harness.py')) {
        $results.harness = Invoke-Step $dir 'harness' { & $python -m unittest discover -s tools/hardware-tests -p 'test_*.py' }
        # unittest exits 0 when it finds nothing to run.
        if (-not (Select-String -Path (Join-Path $dir 'harness.err') -Pattern '^Ran [1-9]' -Quiet)) { $results.harness = 1 }
    }
    # Skipped where there is no Node.
    if ((Test-Path (Join-Path $repo 'package.json')) -and (Get-Command npm -ErrorAction SilentlyContinue)) {
        $results.web = Invoke-Step $dir 'web' { npm run test:web }
    } elseif (Test-Path (Join-Path $repo 'package.json')) {
        Write-Host 'web tests SKIPPED: no npm'
    }
    if ($Firmware) {
        $results.firmware = Invoke-Step $dir 'firmware' { & $pio run -e esp32_s3_zero }
        Get-Content (Join-Path $dir 'firmware.out') | Select-String '^(RAM|Flash):' | Out-Host
    }

    $green = @($results.Values | Where-Object { $_ -ne 0 }).Count -eq 0
    $summary = ($results.Keys | ForEach-Object { "$_=$($results[$_])" }) -join ' '
    $script:report += "{0}  {1,-5}  {2}  {3}" -f $Sha.Substring(0, 9), $(if ($green) { 'GREEN' } else { 'RED' }),
        $summary, (git log -1 --format='%s')
    return $green
}

# The verdict script is copied out first: older commits being tested may not carry it.
$script:verdict = Join-Path $env:TEMP "sporacus-verdict-$PID.ps1"
Copy-Item (Join-Path $PSScriptRoot 'assert-test-verdict.ps1') $script:verdict
$script:report = @()
$green = $true
$timer = [Diagnostics.Stopwatch]::StartNew()
try {
    if ($Stage -ne 'tests') {
        Write-Host "== tip" -ForegroundColor Cyan
        $green = Test-Commit $tip $true
    }
    if ($green -and $Stage -ne 'tip') {
        foreach ($c in @($commits | Where-Object { $_ -ne $tip })) {
            Write-Host "== $($c.Substring(0, 9))" -ForegroundColor Cyan
            $green = Test-Commit $c $false
            if (-not $green) { break }
        }
    }
}
finally {
    git checkout --quiet $startRef
    $restored = $LASTEXITCODE -eq 0
    Remove-Item $script:verdict -ErrorAction SilentlyContinue
}

if (-not $restored) {
    Write-Host "could not check out $startRef again; HEAD is detached" -ForegroundColor Red
    $green = $false
}
if ($script:report.Count -eq 0) {
    Write-Host "nothing was verified" -ForegroundColor Red
    $green = $false
}
Write-Host "`n== summary (logs in $logRoot)" -ForegroundColor Yellow
$script:report | ForEach-Object { Write-Host $_ }
Write-Host ("total {0:mm\:ss}" -f $timer.Elapsed)
if ($green) { Write-Host "GREEN" -ForegroundColor Green; exit 0 }
Write-Host "RED" -ForegroundColor Red
exit 1
