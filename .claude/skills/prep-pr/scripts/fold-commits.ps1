<#
.SYNOPSIS
  Fold a branch's smaller commits into their nearest kept predecessor.

.DESCRIPTION
  Phase 3 of the prep-pr skill. A branch should read as the fewest
  independently meaningful commits, not as a transcript of how it was built.
  This keeps the commits you name and folds every other commit into the
  nearest preceding kept commit (a squash), so history keeps one commit per
  independently revertable/reviewable change.

  Folding is done with a scripted `git rebase -i`: a generated .cmd file is
  handed to GIT_SEQUENCE_EDITOR and overwrites the todo list, so no
  interactive editor is involved. Folding is patch-replay in the original
  order, so it cannot conflict on a linear branch.

  The final tree is asserted byte-identical to the pre-fold tree: this script
  only rewrites history, never content. If the assertion fails, it prints the
  old tip SHA so you can `git reset --hard` back.

  It does NOT rewrite messages. After folding, the surviving commit messages
  are the kept commits' own; amend each to carry the folded commits' *why*.

  Run it after `git rebase -i --autosquash` (so no fixup!/squash! commits
  remain), and before verification.

.PARAMETER Base
  Base ref. Default: origin/main.

.PARAMETER Keep
  Comma- or space-separated commit SHAs (any unambiguous prefix) to preserve,
  in branch order. The first commit of the branch must be kept.

.PARAMETER List
  Print the branch's commits with short SHAs and subjects, then exit.

.PARAMETER DryRun
  Print the todo that would be replayed, then exit.

.EXAMPLE
  powershell -File fold-commits.ps1 -List
  powershell -File fold-commits.ps1 -Keep 4f2a1c9,9d3b0e1
#>
param(
    [string]$Base = 'origin/main',
    [string]$Keep = '',
    [switch]$List,
    [switch]$DryRun
)

$ErrorActionPreference = 'Stop'
$repo = (& git rev-parse --show-toplevel).Trim()
Set-Location $repo

$commits = @((git rev-list --reverse "$Base..HEAD") | Where-Object { $_ })
if (-not $commits) { throw "no commits in $Base..HEAD" }

if ($List) {
    $i = 0
    foreach ($c in $commits) {
        $i++
        $short = $c.Substring(0, 9)
        $subject = (git log -1 --format='%s' $c).Trim()
        Write-Host ("{0,2}. {1}  {2}" -f $i, $short, $subject)
    }
    exit 0
}

$want = @($Keep | ForEach-Object { if ($_) { $_ -split '[,\s]+' } } | Where-Object { $_ })
if ($want.Count -eq 0) { throw "-Keep is required (use -List to see the commits)" }

# Resolve prefixes to full SHAs and require them to be on this branch.
$kept = @()
foreach ($w in $want) {
    $full = (& git rev-parse --verify --quiet "$w^{commit}")
    if (-not $full) { throw "not a commit: $w" }
    $full = $full.Trim()
    if ($commits -notcontains $full) { throw "$w is not in $Base..HEAD" }
    $kept += $full
}
if ($commits[0] -ne $kept[0]) {
    throw ("the first commit ({0}) must be kept - there is no earlier commit to fold it into" -f $commits[0].Substring(0, 9))
}

$todo = New-Object System.Collections.Generic.List[string]
$keptSet = @{}
foreach ($k in $kept) { $keptSet[$k] = $true }
$folded = 0
foreach ($c in $commits) {
    $cmd = if ($keptSet.ContainsKey($c)) { 'pick' } else { 'fixup'; $folded++ }
    $todo.Add("$cmd $c")
}

Write-Host ("commits: {0} -> {1} ({2} folded)" -f $commits.Count, $kept.Count, $folded)
if ($DryRun) { $todo | ForEach-Object { Write-Host $_ }; exit 0 }
if ($folded -eq 0) { Write-Host "nothing to fold"; exit 0 }

$beforeTree = (& git rev-parse 'HEAD^{tree}').Trim()
$oldTip = (& git rev-parse HEAD).Trim()

$dir = Join-Path $repo '.pio\fold'
New-Item -ItemType Directory -Force -Path $dir | Out-Null
$todoPath = Join-Path $dir 'todo.txt'
$editorPath = Join-Path $dir 'sequence-editor.cmd'
[IO.File]::WriteAllLines($todoPath, [string[]]$todo)
# Git appends the todo path as %1; overwrite whatever it generated.
[IO.File]::WriteAllText($editorPath, "@copy /Y `"$todoPath`" `"%~1`" >NUL`r`n")

$savedEditor = $env:GIT_SEQUENCE_EDITOR
$env:GIT_SEQUENCE_EDITOR = "`"$editorPath`""
try {
    # git reports progress on stderr, which PowerShell turns into ErrorRecords: terminating under
    # 'Stop', and red even on success unless printed as text (an empty line prints as the type name).
    $ErrorActionPreference = 'Continue'
    & git rebase -i $Base 2>&1 | ForEach-Object { "$_" } |
        Where-Object { $_ -ne 'System.Management.Automation.RemoteException' } | Out-Host
    if ($LASTEXITCODE -ne 0) { throw "git rebase failed (exit $LASTEXITCODE) - resolve or abort, then re-run" }
} finally {
    $ErrorActionPreference = 'Stop'
    if ($null -eq $savedEditor) { Remove-Item Env:GIT_SEQUENCE_EDITOR -EA SilentlyContinue }
    else { $env:GIT_SEQUENCE_EDITOR = $savedEditor }
    Remove-Item $dir -Recurse -Force -EA SilentlyContinue
}

$afterTree = (& git rev-parse 'HEAD^{tree}').Trim()
if ($afterTree -ne $beforeTree) {
    Write-Host "TREE CHANGED during fold - content was altered, not just history" -ForegroundColor Red
    Write-Host "old tip: $oldTip  (git reset --hard $oldTip)" -ForegroundColor Red
    exit 1
}
$count = @((git rev-list "$Base..HEAD") | Where-Object { $_ }).Count
Write-Host ("ok: {0} commit(s), tree unchanged ({1})" -f $count, $afterTree.Substring(0, 9)) -ForegroundColor Green
Write-Host "now rewrite the surviving messages to carry the folded commits' why"
exit 0
