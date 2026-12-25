<#
.SYNOPSIS
  Assert that a `pio test --json-output` run actually passed every test program.

.DESCRIPTION
  `pio test`'s exit code is not a verdict: a program that runs ZERO test cases exits 0, so an empty
  or truncated run looks like a pass. The JSON report (the last line of stdout) has one row per
  (env, program); every expected program must be PASSED, with no errors or failures and a non-zero
  case count. No expected case count is recorded, so adding tests never touches this file.

.PARAMETER JsonPath
  File holding the stdout of `pio test --json-output`.

.PARAMETER Env
  The PlatformIO env the run targeted; only its rows are judged.

.PARAMETER ExpectedPrograms
  Comma-separated test program (directory) names that must have a passing row.
#>
param(
    [Parameter(Mandatory = $true)][string]$JsonPath,
    [Parameter(Mandatory = $true)][string]$Env,
    [string[]]$ExpectedPrograms = @()
)

$ErrorActionPreference = 'Stop'

function Stop-Red([string]$Text) {
    Write-Host "  test verdict: FAIL - $Text" -ForegroundColor Red
    exit 1
}

# `powershell -File` binds one string per parameter, so expand a comma list.
$ExpectedPrograms = @($ExpectedPrograms | ForEach-Object { if ($_) { $_ -split '[,\s]+' } } | Where-Object { $_ })
if ($ExpectedPrograms.Count -eq 0) { Stop-Red 'no expected programs supplied' }

$line = Get-Content $JsonPath -ErrorAction SilentlyContinue |
    Where-Object { $_.TrimStart().StartsWith('{') } |
    Select-Object -Last 1
if (-not $line) { Stop-Red "no JSON report in $JsonPath (run did not complete)" }
try { $report = $line | ConvertFrom-Json } catch { Stop-Red "unparseable JSON report: $_" }

$rows = @($report.test_suites | Where-Object { $_.env_name -eq $Env })
$total = 0
foreach ($want in $ExpectedPrograms) {
    $row = $rows | Where-Object { $_.test_name -eq $want } | Select-Object -First 1
    if (-not $row) { Stop-Red "${want}: no row in the report (program never ran)" }
    if ($row.status -ne 'PASSED' -or $row.error_nums -gt 0 -or $row.failure_nums -gt 0 -or $row.testcase_nums -le 0) {
        Stop-Red ("{0}: status {1}, errors={2} failures={3} cases={4}" -f $want, $row.status,
            $row.error_nums, $row.failure_nums, $row.testcase_nums)
    }
    $total += $row.testcase_nums
}

Write-Host ("  test verdict: PASS - {0} program(s), {1} case(s)" -f $ExpectedPrograms.Count, $total) -ForegroundColor Green
exit 0
