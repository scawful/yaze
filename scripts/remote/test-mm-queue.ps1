# Run under PowerShell 7 on a Windows worker. Uses only a new temp directory.
param([string]$Fixture, [string]$Child)
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'mm-queue.ps1')
$sha = '1' * 40
if ($Child) {
  $handle = Enter-MmBuildQueue $Fixture ([TimeSpan]::FromSeconds(15)) $sha
  try {
    [IO.File]::AppendAllText((Join-Path $Fixture 'order'), $Child)
    Start-Sleep -Milliseconds 100
  } finally { $handle.Dispose() }
  exit 0
}

$root = [IO.Directory]::CreateTempSubdirectory('test-mm-queue-').FullName
$waiting = Join-Path $root 'waiting'
$children = @()
function Assert-Count([int]$want) {
  $limit = [DateTime]::UtcNow.AddSeconds(7)
  do {
    if ([IO.Directory]::GetFiles($waiting, '*.ticket').Length -eq $want) { return }
    Start-Sleep -Milliseconds 50
  } while ([DateTime]::UtcNow -lt $limit)
  throw "Expected $want tickets in $waiting"
}

$lock = Enter-MmBuildQueue $root ([TimeSpan]::Zero) $sha
try {
  Assert-Count 0
  try {
    $other = Enter-MmBuildQueue $root ([TimeSpan]::Zero) $sha
    $other.Dispose()
    throw 'Concurrent acquisition'
  } catch {
    if ($_.Exception.Message -notmatch 'Queue timeout before checkout') { throw }
  }
  Assert-Count 0
  foreach ($label in 'A','B','C') {
    $start = [Diagnostics.ProcessStartInfo]::new((Get-Process -Id $PID).Path)
    $start.UseShellExecute = $false
    foreach ($arg in @('-NoProfile','-NonInteractive','-File',$PSCommandPath,'-Fixture',$root,'-Child',$label)) {
      $start.ArgumentList.Add($arg)
    }
    $children += [Diagnostics.Process]::Start($start)
    Assert-Count $children.Count
  }
  if (Test-Path (Join-Path $root 'order')) { throw 'A worker entered with the test lock held' }
} finally { $lock.Dispose() }

foreach ($process in $children) {
  if (-not $process.WaitForExit(20000) -or $process.ExitCode -ne 0) { throw 'Child failed' }
  $process.Dispose()
}
Assert-Count 0
if ([IO.File]::ReadAllText((Join-Path $root 'order')) -ne 'ABC') { throw 'Incorrect order' }
# A ticket without an active owner must not block the next run.
[IO.File]::WriteAllText((Join-Path $waiting '0000000000000000000-closed.ticket'), '')
$lock = Enter-MmBuildQueue $root ([TimeSpan]::Zero) $sha
$lock.Dispose()
Assert-Count 1
[IO.Directory]::Delete($root, $true)
Write-Output 'PASS: mutual exclusion, timeout, FIFO, release, orphan recovery'
