# Return an exclusive handle. The caller holds it through sync, build and test.
# Waiting jobs own open tickets, so Windows drops them even on a dropped SSH session.
function Enter-MmBuildQueue {
  param([string]$Root, [TimeSpan]$Timeout, [string]$Commit)

  $waiting = [IO.Directory]::CreateDirectory((Join-Path $Root 'waiting')).FullName
  $lockPath = Join-Path $Root 'build.lock'
  $ownerPath = Join-Path $Root 'build.lock.owner'
  $clock = [Diagnostics.Stopwatch]::StartNew()
  $name = '{0:D19}-{1}-{2}-{3}.ticket' -f [DateTime]::UtcNow.Ticks, $PID, $Commit.Substring(0,12), [guid]::NewGuid().ToString('N')
  $entry = Join-Path $waiting $name
  $ticket = [IO.FileStream]::new($entry, 'CreateNew', 'ReadWrite', 'None', 4096, [IO.FileOptions]::DeleteOnClose)
  try {
    $last = -1
    while ($true) {
      $ahead = 0
      foreach ($file in [IO.Directory]::GetFiles($waiting, '*.ticket')) {
        if ([StringComparer]::Ordinal.Compare([IO.Path]::GetFileName($file), $name) -ge 0) { continue }
        try {
          # A leftover without a live exclusive handle cannot hold up the queue.
          [IO.File]::Open($file, 'Open', 'Read', 'ReadWrite, Delete').Dispose()
        } catch [IO.FileNotFoundException] {
          continue
        } catch [IO.IOException] {
          if (($_.Exception.HResult -band 0xffff) -ne 32) { throw }
          $ahead++
        }
      }
      if ($ahead -eq 0) {
        try {
          return [IO.File]::Open($lockPath, 'OpenOrCreate', 'ReadWrite', 'None')
        } catch [IO.IOException] {
          if (($_.Exception.HResult -band 0xffff) -ne 32) { throw }
        }
      }
      if ($last -ne $ahead) {
        $owner = Get-Content -LiteralPath $ownerPath -ErrorAction SilentlyContinue
        [Console]::WriteLine("[mm] waiting for build lock. Earlier waiters: $ahead. Owner: $owner")
        $last = $ahead
      }
      $remaining = ($Timeout - $clock.Elapsed).TotalMilliseconds
      if ($remaining -le 0) {
        throw "Queue timeout before checkout after $($Timeout.TotalMinutes) min. Earlier waiters: $ahead. No build started."
      }
      Start-Sleep -Milliseconds ([int][math]::Min(1000, [math]::Ceiling($remaining)))
    }
  } finally {
    $ticket.Dispose()
  }
}
