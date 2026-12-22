# mm-build.ps1 - Windows side of scripts/remote/mm-test.sh (PowerShell 7).
#
# mm-test.sh uploads this file, job.txt and an optional git bundle into
# <root>\jobs\<id>\, then runs:
#   pwsh -NoProfile -File <root>\jobs\<id>\mm-build.ps1 -JobDir <root>\jobs\<id>
#
# Layout (everything under the remote user's profile, no admin rights needed):
#   %USERPROFILE%\src\yaze            clone that receives immutable commit refs
#   %USERPROFILE%\src\yw\<slot>       warm worktree per preset and config
#   %USERPROFILE%\src\yaze-remote     jobs\, mods\ (submodule mirrors), cpm\,
#                                     ccache\, stamps\, build.lock,
#                                     tools\ninja, tools\ccache (portable exes)
#
# Exit codes: 0 pass, 1 tests failed, 2 configure/build failed, 3 setup error.
param([Parameter(Mandatory = $true)][string]$JobDir)

$ErrorActionPreference = 'Continue'
$PSStyle.OutputRendering = 'PlainText'
[Console]::OutputEncoding = [Text.UTF8Encoding]::new($false)
$OutputEncoding = [Text.UTF8Encoding]::new($false)

function Say([string]$m) { [Console]::Out.WriteLine("[mm] $m"); [Console]::Out.Flush() }
function Fail([int]$code, [string]$m) {
  Say "ERROR: $m"
  "exit=$code", "sha=$($job.sha)", "error=$m" | Set-Content -LiteralPath (Join-Path $Out 'failure.txt')
  exit $code
}

# Runs a native command, appending stdout+stderr to $Log. Returns the exit code.
function Run([string]$Log, [string]$Exe, [string[]]$Argv) {
  "`n>>> $Exe $($Argv -join ' ')" | Out-File -Append -FilePath $Log
  & $Exe @Argv *>> $Log
  return $LASTEXITCODE
}
function GitOk([string[]]$Argv) {
  $rc = Run $script:GitLog 'git' $Argv
  if ($rc -ne 0) { Fail 3 "git $($Argv -join ' ') failed ($rc); see out\git.log" }
}

$JobDir = (Resolve-Path $JobDir).Path
$Out = Join-Path $JobDir 'out'
New-Item -ItemType Directory -Force -Path $Out | Out-Null
$script:GitLog = Join-Path $Out 'git.log'

# --- job parameters -----------------------------------------------------------
$job = @{}
foreach ($line in Get-Content (Join-Path $JobDir 'job.txt')) {
  if ($line -match '^([a-z_]+)=(.*)$') { $job[$Matches[1]] = $Matches[2].Trim() }
}
$checks = @{
  sha = '^[0-9a-f]{40}$'; slug = '^[A-Za-z0-9._-]{1,48}$'; mode = '^(unit|stable|filter|build)$'
  preset = '^[A-Za-z0-9_-]+$'; config = '^[A-Za-z]+$'; targets = '^[A-Za-z0-9_.+ -]+$'
  filter = '^[A-Za-z0-9_*?:./-]*$'; gtest_args = '^[A-Za-z0-9_=,.:/ -]*$'
  jobs = '^[0-9]*$'; clean = '^[01]$'; ccache = '^[01]?$'
  objects = '^[A-Za-z0-9_./+ -]*$'
  bundle = '^[A-Za-z0-9._-]*$'; bundle_ref = '^(refs/[A-Za-z0-9._/-]+)?$'
  origin = '^(https://[A-Za-z0-9._/-]+)?$'; max_worktrees = '^[0-9]+$'; lock_wait_min = '^[0-9]+$'
  oos_rom_sha = '^([0-9a-f]{64})?$'
}
foreach ($k in $checks.Keys) {
  if (-not $job.ContainsKey($k)) { $job[$k] = '' }
  if ($job[$k] -notmatch $checks[$k]) { Fail 3 "job.txt: invalid $k='$($job[$k])'" }
}
$Home_ = $env:USERPROFILE
$objectFiles = @($job.objects -split ' ' | Where-Object { $_ })
if ($objectFiles.Count -or $job.targets -eq 'selected-objects') {
  if ($job.mode -ne 'build' -or $job.targets -ne 'selected-objects' -or $job.clean -eq '1' -or
      -not $objectFiles.Count -or $objectFiles.Count -gt 32) { Fail 3 'invalid object-only request' }
  foreach ($file in $objectFiles) {
    if ($file -notmatch '^(src|test)/([a-z0-9_+.-]+/)*[a-z0-9_+.-]+\.(cc|c|cpp|cxx|h|hh|hpp|hxx|inc|inl)$' -or
        $file -match '/\.{1,2}/' -or $file.Length -gt 220) { Fail 3 'invalid project source' }
  }
}
if ($Home_ -match '\s') { Fail 3 "USERPROFILE contains whitespace: $Home_" }
$Root = Split-Path (Split-Path $JobDir)           # ...\yaze-remote
$Repo = Join-Path $Home_ 'src\yaze'
$WtRoot = Join-Path $Home_ 'src\yw'
# Runners older than f84273944, still uploaded by stale checkouts, delete
# worktrees and job dirs after building. They only look for ninja/ccache in
# %USERPROFILE%\tools, so keeping the tools under <root>\tools makes them stop
# before syncing.
$Tools = Join-Path $Root 'tools'
$LegacyTools = Join-Path $Home_ 'tools'
$legacyArmed = (Test-Path "$LegacyTools\ninja\ninja.exe") -and (Test-Path "$LegacyTools\ccache\ccache.exe")
# The build lock serializes all jobs. Share one incremental build per preset
# and configuration. A host may pin an existing warm, stamped worker by name.
$key = "$($job.preset)-$($job.config)".ToLowerInvariant()
$slot = "mm-$key"
$slotFile = Join-Path $Root "slots\$key.txt"
if (Test-Path -LiteralPath $slotFile) {
  $slot = (Get-Content -Raw -LiteralPath $slotFile -ErrorAction Stop).Trim()
  if ($slot -notmatch '^[A-Za-z0-9_-][A-Za-z0-9._-]{0,63}$' -or $slot.EndsWith('.')) {
    Fail 3 "Invalid worker name in $slotFile"
  }
}
$Wt = Join-Path $WtRoot $slot
$stamp = Join-Path $Root "stamps\$slot"
$BuildDir = Join-Path $Wt "build\presets\$($job.preset)"
$times = [ordered]@{}
$wait = [Diagnostics.Stopwatch]::StartNew()

# Verify the job-owned fixture before sync/compilation; never a user project.
$oosRom = $null
if ($job.oos_rom_sha) {
  $oosRom = Join-Path $JobDir 'test-rom.sfc'
  if (-not (Test-Path -LiteralPath $oosRom -PathType Leaf)) { Fail 3 'Oracle test fixture missing' }
  try { $oosHash = (Get-FileHash -LiteralPath $oosRom -Algorithm SHA256 -ErrorAction Stop).Hash.ToLowerInvariant() }
  catch { Fail 3 'Oracle test fixture could not be read' }
  if ($oosHash -ne $job.oos_rom_sha) {
    Fail 3 'Oracle test fixture SHA-256 mismatch'
  }
  [ordered]@{path = $oosRom; sha256 = $job.oos_rom_sha} | ConvertTo-Json |
    Set-Content (Join-Path $Out 'oos-rom.json')
  Say "Oracle test fixture verified: $($job.oos_rom_sha)"
}

# --- lock: one build at a time on this machine ---------------------------------
$ownerPath = Join-Path $Root 'build.lock.owner'
try {
  . (Join-Path $PSScriptRoot 'mm-queue.ps1')
  $lock = Enter-MmBuildQueue $Root ([TimeSpan]::FromMinutes([int]$job.lock_wait_min)) $job.sha
} catch { Fail 3 $_.Exception.Message }
$times.lock_wait_s = [math]::Round($wait.Elapsed.TotalSeconds, 1)
try {
"$($job.who) $($job.slug) $($job.sha.Substring(0,12)) since $(Get-Date -Format s) pid=$PID" | Set-Content $ownerPath
# Stay responsive for whoever is using the PC.
(Get-Process -Id $PID).PriorityClass = 'BelowNormal'

# --- toolchain -----------------------------------------------------------------
$cmakeExe = (Get-Command cmake -ErrorAction SilentlyContinue).Source   # before vcvars puts VS's copy first
if ($legacyArmed) {
  Say "WARNING: $LegacyTools\ninja and \ccache exist, so stale pre-f84273944 runners can still delete worktrees and job dirs here; move both into $Tools"
  if (-not (Test-Path "$Tools\ninja\ninja.exe")) { $Tools = $LegacyTools }
}
foreach ($t in @("$Tools\ninja\ninja.exe", "$Tools\ccache\ccache.exe")) {
  if (-not (Test-Path $t)) { Fail 3 "missing $t (see scripts/remote/README.md, one-time setup)" }
}
if (-not $cmakeExe) { Fail 3 'cmake not found on PATH' }
$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vs) { Fail 3 'no Visual Studio with the C++ x64 toolset found' }
$envCmd = Join-Path $JobDir 'vcvars-env.cmd'
"@call `"$vs\VC\Auxiliary\Build\vcvars64.bat`" >nul 2>&1`r`n@set" | Set-Content -Encoding ascii $envCmd
foreach ($line in (& cmd.exe /d /c $envCmd)) {
  $i = $line.IndexOf('=')
  if ($i -gt 0) { [Environment]::SetEnvironmentVariable($line.Substring(0, $i), $line.Substring($i + 1)) }
}
$clangCl = "$vs\VC\Tools\Llvm\x64\bin\clang-cl.exe"
if (-not (Test-Path $clangCl)) { Fail 3 "clang-cl not found at $clangCl (VS component 'C++ Clang tools for Windows')" }
# CI (ci.yml setup-build) builds Windows with clang-cl from the MSVC dev environment.
$env:CC = $clangCl; $env:CXX = $clangCl
$env:PATH = "$Tools\ninja;$Tools\ccache;$(Split-Path $cmakeExe);$env:PATH"
$env:CPM_SOURCE_CACHE = Join-Path $Root 'cpm'
$env:CCACHE_DIR = Join-Path $Root 'ccache'
# Worktrees share hits through relative paths. Keep the CPM cache out of base_dir:
# relativized CPM include paths overflow MAX_PATH in ninja's /showIncludes parsing.
$env:CCACHE_BASEDIR = $WtRoot
$env:CCACHE_NOHASHDIR = '1'
$env:CCACHE_MAXSIZE = '25GiB'
$env:CCACHE_SLOPPINESS = 'pch_defines,time_macros'
if ($job.ccache -eq '0') { $env:CCACHE_DISABLE = '1' }

# --- sync sources ----------------------------------------------------------------
$sw = [Diagnostics.Stopwatch]::StartNew()
if (-not (Test-Path (Join-Path $Repo '.git'))) {
  if (-not $job.origin) { Fail 3 "$Repo missing and no origin URL given" }
  Say "cloning $($job.origin) -> $Repo (one-time)"
  GitOk @('clone', '--quiet', '--no-checkout', $job.origin, $Repo)
}
GitOk @('-C', $Repo, 'config', 'core.longpaths', 'true')
$ref = "refs/mm/commits/$($job.sha)"
if ($job.bundle) {
  $bundlePath = Join-Path $JobDir $job.bundle
  GitOk @('-C', $Repo, 'fetch', '--quiet', '--no-write-fetch-head', $bundlePath, "+$($job.bundle_ref):$ref")
  Remove-Item $bundlePath -Force
} else {
  GitOk @('-C', $Repo, 'update-ref', $ref, $job.sha)
}
& git -C $Repo cat-file -e "$($job.sha)^{commit}" 2>$null
if ($LASTEXITCODE -ne 0) { Fail 3 "commit $($job.sha) not present after fetch" }

function Check-Worktree([bool]$RequireStamp) {
  # A matching directory name alone is never authority to reset a checkout.
  foreach ($dir in @($WtRoot, $Wt, (Join-Path $Wt '.git'), (Join-Path $Wt 'build'),
                     (Join-Path $Wt 'build\presets'), $BuildDir)) {
    if ((Test-Path -LiteralPath $dir) -and
        ((Get-Item -Force -LiteralPath $dir -ErrorAction Stop).Attributes -band [IO.FileAttributes]::ReparsePoint)) {
      Fail 3 "Linked worktree or build path: $dir"
    }
  }
  $identity = @(& git -C $Wt rev-parse --path-format=absolute --git-common-dir --show-toplevel HEAD)
  if ($LASTEXITCODE -ne 0 -or $identity.Count -ne 3 -or
      [IO.Path]::GetFullPath($identity[0]) -ne (Join-Path $Repo '.git') -or
      [IO.Path]::GetFullPath($identity[1]) -ne $Wt) {
    Fail 3 "Refusing a foreign checkout at $Wt"
  }
  & git -C $Wt symbolic-ref --quiet HEAD *> $null
  if ($LASTEXITCODE -ne 1) { Fail 3 "Expected a detached worktree at $Wt" }
  if ($RequireStamp) {
    $recorded = Get-Content -Raw -LiteralPath $stamp -ErrorAction SilentlyContinue
    if (-not $recorded -or $recorded.Trim() -ne $identity[2]) {
      Fail 3 "Missing or stale worker stamp for $Wt. Existing checkout preserved."
    }
  } elseif ($identity[2] -ne $job.sha) {
    Fail 3 "Checkout differs from the submitted commit: $($identity[2])"
  }
  $dirty = @(& git -C $Wt status --porcelain --untracked-files=normal --ignore-submodules=none --ignored=matching)
  if ($LASTEXITCODE -ne 0) { Fail 3 "Cannot inspect $Wt" }
  $unexpected = @($dirty | Where-Object { $_ -ne '!! build/' })
  if ($unexpected.Count) {
    Fail 3 "Existing files preserved in $Wt. Review the first change: $($unexpected[0])"
  }
  return $identity[2]
}

if (Test-Path -LiteralPath (Join-Path $Wt '.git') -PathType Leaf) {
  $previous = Check-Worktree $true
  GitOk @('-C', $Wt, 'checkout', '--quiet', '--detach', '--no-overwrite-ignore', $job.sha)
} else {
  if (Test-Path -LiteralPath $Wt) { Fail 3 "Existing unregistered slot at $Wt" }
  New-Item -ItemType Directory -Force -Path $WtRoot -ErrorAction Stop | Out-Null
  Say "creating worktree $Wt"
  GitOk @('-C', $Repo, 'worktree', 'add', '--quiet', '--detach', $Wt, $job.sha)
}

# Submodules clone from local bare mirrors (<root>\mods) so a new worktree does not
# re-download SDL/imgui. The mirror URL lives in the shared repo config.
$mods = Join-Path $Root 'mods'
New-Item -ItemType Directory -Force -Path $mods | Out-Null
$subUrls = & git -C $Wt config -f .gitmodules --get-regexp '^submodule\..*\.url$'
foreach ($entry in $subUrls) {
  if ($entry -notmatch '^submodule\.(.+)\.url\s+(\S+)$') { continue }
  $name = $Matches[1]; $url = $Matches[2]
  $path = (& git -C $Wt config -f .gitmodules --get "submodule.$name.path")
  $pin = ((& git -C $Wt ls-tree HEAD $path) -split '\s+')[2]
  $mirror = Join-Path $mods (($name -replace '[\\/]', '_') + '.git')
  if (-not (Test-Path $mirror)) {
    Say "mirroring submodule $name (one-time)"
    GitOk @('clone', '--quiet', '--mirror', $url, $mirror)
  }
  if ($pin) {
    & git -C $mirror cat-file -e "$pin^{commit}" 2>$null
    if ($LASTEXITCODE -ne 0) { GitOk @('-C', $mirror, 'fetch', '--quiet', 'origin') }
    & git -C $mirror cat-file -e "$pin^{commit}" 2>$null
    if ($LASTEXITCODE -ne 0) { GitOk @('-C', $mirror, 'fetch', '--quiet', 'origin', "+$($pin):refs/pinned/$pin") }
  }
  GitOk @('-C', $Repo, 'config', "submodule.$name.url", ($mirror -replace '\\', '/'))
}
GitOk @('-C', $Wt, '-c', 'protocol.file.allow=always', 'submodule', 'update', '--init', '--recursive', '--checkout', '--quiet')
$checkedHead = Check-Worktree $false
$times.sync_s = [math]::Round($sw.Elapsed.TotalSeconds, 1)
New-Item -ItemType Directory -Force -Path (Join-Path $Root 'stamps') | Out-Null
Set-Content -LiteralPath $stamp -Value $checkedHead -ErrorAction Stop
Say "sync ok ($($times.sync_s)s): $($job.slug) @ $($job.sha.Substring(0,12))"

# --- configure + build -------------------------------------------------------------
$jobs = if ($job.jobs) { [int]$job.jobs } else {
  # ~1.2 GB per clang-cl job, capped by free RAM (the PC also runs other work).
  $freeGb = (Get-CimInstance Win32_OperatingSystem).FreePhysicalMemory / 1MB
  [math]::Max(4, [math]::Min([Environment]::ProcessorCount, [int][math]::Floor($freeGb / 1.2)))
}
$buildFlags = @()
if ($job.clean -eq '1') { $buildFlags += '--clean-first' }
$configurationStamp = Join-Path $Root "stamps/$slot.configured"
$configured = Get-Content -LiteralPath $configurationStamp -ErrorAction SilentlyContinue
$buildLog = Join-Path $Out 'build.log'
# CMake's clang-cl module overwrites -D...STANDARD_COMPILE_OPTION. Apply
# the equivalent spelling after project() selects the compiler. Keep it at
# a stable path so Ninja never depends on a job that has already finished.
$rules = @'
if(CMAKE_CXX_COMPILER_ID STREQUAL "Clang" AND CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
  foreach(flag CMAKE_CXX23_STANDARD_COMPILE_OPTION CMAKE_CXX23_EXTENSION_COMPILE_OPTION)
    if(DEFINED ${flag})
      string(REGEX REPLACE "^-clang:-std=" "-Xclang=-std=" ${flag} "${${flag}}")
    endif()
  endforeach()
endif()
'@
$ruleFile = Join-Path $Root 'stamps/clang-cl-ccache-v1.cmake'
if (-not (Test-Path -LiteralPath $ruleFile)) {
  Set-Content -LiteralPath $ruleFile -Value $rules -NoNewline -Encoding ascii -ErrorAction Stop
}
if ((Get-Content -Raw -LiteralPath $ruleFile) -cne $rules) { Fail 3 "unexpected compiler rules at $ruleFile" }
$configuration = "$($job.sha) clang-cl-ccache-v1"
& ccache -z *> $null
if ($job.clean -eq '1' -or $configured -ne $configuration -or -not (Test-Path (Join-Path $BuildDir 'build.ninja'))) {
  $sw.Restart()
  Push-Location $Wt
  # /Z7 (embedded debug info) instead of /Zi so ccache can cache RelWithDebInfo objects.
  # Override CMake's -clang:-std=c++23 flag and disable PCH so ccache 4.14 caches clang-cl TUs.
  # OPENSSL_NO_ASM: gRPC's BoringSSL would need NASM (CI installs it with choco).
  $rc = Run $buildLog 'cmake' @('--preset', $job.preset, '-DCMAKE_POLICY_DEFAULT_CMP0141=NEW',
    '-DCMAKE_MSVC_DEBUG_INFORMATION_FORMAT=Embedded',
    '-UCMAKE_CXX23_STANDARD_COMPILE_OPTION', '-UCMAKE_CXX23_EXTENSION_COMPILE_OPTION',
    "-DCMAKE_PROJECT_yaze_INCLUDE:FILEPATH=$ruleFile",
    '-DCMAKE_DISABLE_PRECOMPILE_HEADERS=ON',
    '-DOPENSSL_NO_ASM=ON')
  Pop-Location
  $times.configure_s = [math]::Round($sw.Elapsed.TotalSeconds, 1)
  if ($rc -ne 0) {
    Select-String -Path $buildLog -Pattern 'CMake Error|error' | Select-Object -Last 25 | ForEach-Object { Say "  $($_.Line)" }
    Fail 2 "configure failed ($($times.configure_s)s); see out\build.log"
  }
  Set-Content -LiteralPath $configurationStamp -Value $configuration -ErrorAction Stop
  Say "configure ok ($($times.configure_s)s)"
}
$targets = @($job.targets -split '\s+' | Where-Object { $_ })
$sw.Restart()
if ($objectFiles.Count) {
  Push-Location $Wt
  $rc = Run $buildLog 'python' (@('-I', (Join-Path $JobDir 'windows-pr-objects.py'),
    $BuildDir, $job.config, '--jobs', "$jobs", '--receipt', (Join-Path $Out 'objects.json'),
    '--only') + $objectFiles)
  Pop-Location
} else {
  $rc = Run $buildLog 'cmake' (@('--build', $BuildDir, '--config', $job.config, '--parallel', "$jobs") + $buildFlags + @('--target') + $targets)
}
$times.build_s = [math]::Round($sw.Elapsed.TotalSeconds, 1)
$stats = (& ccache --print-stats) -join "`n"
$hits = 0; $miss = 0
if ($stats -match '(?m)^direct_cache_hit\s+(\d+)') { $hits += [int]$Matches[1] }
if ($stats -match '(?m)^preprocessed_cache_hit\s+(\d+)') { $hits += [int]$Matches[1] }
if ($stats -match '(?m)^cache_miss\s+(\d+)') { $miss = [int]$Matches[1] }
$unsupported = 0
if ($stats -match '(?m)^unsupported_compiler_option\s+(\d+)') { $unsupported = [int]$Matches[1] }
$ccacheLine = "ccache hits=$hits misses=$miss unsupported_options=$unsupported"
if ($unsupported) { Say "WARNING: $unsupported compilations skipped ccache due to unsupported options" }
if ($rc -ne 0) {
  Select-String -Path $buildLog -Pattern 'FAILED:|error:|error C\d+|error LNK|fatal error' |
    Select-Object -First 40 | ForEach-Object { Say "  $($_.Line)" }
  Fail 2 "build failed ($($times.build_s)s, -j$jobs); see out\build.log"
}
Say "build ok ($($times.build_s)s, -j$jobs, $ccacheLine): $($targets -join ' ')"

$cliCommit = ''
if ($targets -contains 'z3ed') {
  $cli = Join-Path $BuildDir "bin\$($job.config)\z3ed.exe"
  if (-not (Test-Path -LiteralPath $cli -PathType Leaf)) { Fail 2 "Missing $cli" }
  $banner = (& $cli --version) -join "`n"
  if ($LASTEXITCODE -ne 0 -or $banner -notmatch '(?m)^\s*Commit:\s*([0-9a-fA-F]{7,40})\s*$') {
    Fail 2 'Could not read z3ed build identity'
  }
  $cliCommit = $Matches[1].ToLowerInvariant()
  if (-not $job.sha.StartsWith($cliCommit)) { Fail 2 "Stale z3ed $cliCommit, expected $($job.sha)" }
  $banner | Set-Content -LiteralPath (Join-Path $Out 'z3ed-version.txt')
}

# --- tests ---------------------------------------------------------------------------
$testRc = 0
$testLog = Join-Path $Out 'test.log'
# Keep tests away from the PC user's real files. test/yaze_test.cc replaces the two
# YAZE_* dirs with per-process ones under TEMP; these values cover any other
# process ctest starts.
$testHome = Join-Path $JobDir 'testhome'
$env:TEMP = $env:TMP = $testHome          # the isolation test wants docs under TEMP
$env:YAZE_USER_DOCUMENTS_DIR = Join-Path $testHome 'documents'
$env:YAZE_APP_DATA_DIR = Join-Path $testHome 'appdata'
New-Item -ItemType Directory -Force -Path $env:YAZE_USER_DOCUMENTS_DIR, $env:YAZE_APP_DATA_DIR | Out-Null
if ($oosRom) { $env:YAZE_TEST_ROM_OOS = $oosRom }
$junit = Join-Path $Out 'junit.xml'
$reports = @()
$sw.Restart()
if ($job.mode -eq 'unit' -or $job.mode -eq 'stable') {
  $reports += 'junit.xml'
  $label = if ($job.mode -eq 'unit') { '^unit$' } else { '^stable$' }
  $testRc = Run $testLog 'ctest' @('--test-dir', $BuildDir, '--build-config', $job.config,
    '--label-regex', $label, '--no-tests=error', '--output-on-failure', '--timeout', '300',
    '--parallel', "$jobs", '--output-junit', $junit)
} elseif ($job.mode -eq 'filter') {
  # Run the binary (or layered binaries: yaze_test_core, yaze_test_cli,
  # yaze_test_unit) this job just built. Match against each binary's test list
  # when --filter is specified so headless CORE/CLI tests work identically.
  $candidateNames = @('yaze_test_unit.exe', 'yaze_test_core.exe', 'yaze_test_cli.exe')
  $exes = @()
  $targetList = Join-Path $BuildDir 'CMakeFiles\TargetDirectories.txt'
  if (-not (Test-Path -LiteralPath $targetList)) { Fail 2 "Missing CMake target list in $BuildDir" }
  $known = Get-Content -LiteralPath $targetList -ErrorAction Stop
  foreach ($name in $candidateNames) {
    $target = [IO.Path]::GetFileNameWithoutExtension($name)
    if (-not ($known -match "[\\/]$target\.dir$")) { continue }
    $found = Get-Item -ErrorAction SilentlyContinue (Join-Path $BuildDir "bin\$($job.config)\$name")
    if (-not $found) { Fail 2 "Missing $name for $($job.config)" }
    $exes += $found
  }
  if ($exes.Count -eq 0) { Fail 2 'yaze_test_unit.exe not found under the build dir' }
  $selectedExes = @()
  if ($job.filter) {
    foreach ($cand in $exes) {
      $listed = & $cand.FullName --gtest_list_tests "--gtest_filter=$($job.filter)" 2>$null
      if ($LASTEXITCODE -ne 0) { Fail 2 "Could not list tests in $($cand.Name)" }
      if (($listed | Where-Object { $_ -match '^[^ \t].*\.$' })) {
        $selectedExes += $cand
      }
    }
  }
  if ($selectedExes.Count -eq 0) { $selectedExes = @($exes[0]) }
  $testArgs = @()
  if ($job.filter) { $testArgs += "--gtest_filter=$($job.filter)" }
  if ($job.gtest_args) { $testArgs += ($job.gtest_args -split '\s+' | Where-Object { $_ }) }
  Push-Location $BuildDir
  $testRc = 0
  for ($idx = 0; $idx -lt $selectedExes.Count; $idx++) {
    $bin = $selectedExes[$idx]
    $outXml = if ($idx -eq 0) { $junit } else { Join-Path $Out "junit-$($bin.BaseName).xml" }
    $reports += Split-Path $outXml -Leaf
    $rc = Run $testLog $bin.FullName ($testArgs + @("--gtest_output=xml:$outXml"))
    if ($rc -ne 0) { $testRc = $rc }
  }
  Pop-Location
}
$times.test_s = [math]::Round($sw.Elapsed.TotalSeconds, 1)
if ($oosRom) {
  try { $oosHash = (Get-FileHash -LiteralPath $oosRom -Algorithm SHA256 -ErrorAction Stop).Hash.ToLowerInvariant() }
  catch { Fail 1 'Oracle test fixture could not be read after testing' }
  if ($oosHash -ne $job.oos_rom_sha) { Fail 1 'Tests changed the supplied Oracle fixture' }
}
if ($job.mode -ne 'build') {
  $tail = Select-String -Path $testLog -CaseSensitive -Pattern '% tests passed|\[  PASSED  \]|\[  FAILED  \] \d' |
    Select-Object -Last 1
  $skipped = (Select-String -Path $testLog -Pattern '\(Skipped\)\s*$').Count
  Say "tests $(if ($testRc -eq 0) { 'ok' } else { 'FAILED' }) ($($times.test_s)s): $($tail.Line) [ctest skipped: $skipped]"
}

# --- summary + housekeeping ----------------------------------------------------------
$rcFinal = if ($testRc -ne 0) { 1 } else { 0 }
$summary = [ordered]@{
  ref = $job.ref; sha = $job.sha; slug = $job.slug; preset = $job.preset; config = $job.config
  mode = $job.mode; targets = ($targets -join ' '); filter = $job.filter; jobs = $jobs; exit = $rcFinal
  reports = ($reports -join ',')
  ccache = $ccacheLine
  checked_head = $checkedHead; slot = $slot; previous_head = $previous; z3ed_commit = $cliCommit
}
foreach ($k in $times.Keys) { $summary[$k] = $times[$k] }
$summary.GetEnumerator() | ForEach-Object { "$($_.Key)=$($_.Value)" } | Set-Content (Join-Path $Out 'summary.txt')

# Worktrees and job directories can hold protected sources, ROMs, profiles and
# runtime evidence. Age or a cache limit is not a preservation/ownership check.
# Retain them for an explicit inventory/capture/restore/freshness cleanup pass.
# max_worktrees remains accepted in job.txt for older clients; it cannot grant
# automatic removal. Only this job's lock-owner marker is disposable here.
Say 'retaining remote worktrees and job evidence; automatic pruning is disabled'
} finally {
  Remove-Item -LiteralPath $ownerPath -Force -ErrorAction SilentlyContinue
  $lock.Dispose()
}
exit $rcFinal
