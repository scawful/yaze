#!/usr/bin/env bash
# mm-test.sh - build and run yaze tests on the Windows build box over SSH.
#
# Usage: scripts/remote/mm-test.sh <branch|commit> [options]
#   --filter <gtest filter>  run yaze_test_unit directly with --gtest_filter
#   --gtest-args <args>      extra raw flags appended to a direct yaze_test_unit
#                            run, e.g. '--gtest_shuffle --gtest_random_seed=1
#                            --gtest_repeat=5'; implies --filter '*' if --filter
#                            is not also given, so the whole binary runs as one
#                            process (needed to reproduce test-order-dependent
#                            failures, which per-fixture ctest shards do not hit)
#   --full                   run ctest label "stable" (unit + integration, as CI does)
#   --target <cmake target>  build this target instead (repeatable); without
#                            --filter/--full this is a build-only run
#   --object <src/...>       compile a source or direct header consumers only
#                            (repeatable, also accepts test/...)
#   --jobs <n>               build/test parallelism (default: sized to free RAM)
#   --clean                 reconfigure and clean registered build outputs first
#   --no-ccache              compile without ccache (cold timings, cache debugging)
#   --preset <name>          CMake configure preset (default: ci-windows)
#   --results                show local reports for this commit without connecting
#   --out <dir>              override the default per-commit results directory
#   --oos-rom <path>         copy a SHA-256-bound private Oracle test fixture
# Default (no options): build yaze_test_unit and run ctest label "unit".
#
# Works for local-only branches: the commits the PC lacks travel as a git bundle.
# Env: MM_HOST (ssh alias; forces one box), MM_HOSTS (boxes tried in order when
# MM_HOST is unset, default "mm": first ready box with a free build lock, else
# wait on the first reachable), MM_REMOTE_ROOT (runner dir relative to the
# remote home, default src/yaze-remote), MM_MAX_WORKTREES (legacy; no automatic removal),
# MM_LOCK_WAIT_MIN (default 120), MM_CONFIG (build config, default RelWithDebInfo).
# Exit: 0 pass, 1 test failures, 2 configure/build failure, 3 setup/usage error.
# See scripts/remote/README.md.
set -euo pipefail

usage() { sed -n '2,/^# See scripts\/remote\/README.md/p' "$0" | sed 's/^# \{0,1\}//'; exit "${1:-3}"; }
die() { echo "mm-test: $*" >&2; exit 3; }

host="${MM_HOST:-}"
remote_root="${MM_REMOTE_ROOT:-src/yaze-remote}"
preset="ci-windows"
ref="" filter="" gtest_args="" full=0 clean=0 ccache=1 jobs="" out_dir="" targets=()
oos_rom="" oos_rom_sha256=""
objects=()
request_count=$#
list_results=0
while [[ $# -gt 0 ]]; do
  case "$1" in
    -h|--help) usage 0 ;;
    --filter) filter="${2:?--filter needs a value}"; shift 2 ;;
    --gtest-args) gtest_args="${2:?--gtest-args needs a value}"; shift 2 ;;
    --full) full=1; shift ;;
    --target) targets+=("${2:?--target needs a value}"); shift 2 ;;
    --object) objects+=("${2:?--object needs a file}"); shift 2 ;;
    --jobs) jobs="${2:?--jobs needs a value}"; shift 2 ;;
    --clean) clean=1; shift ;;
    --no-ccache) ccache=0; shift ;;
    --preset) preset="${2:?--preset needs a value}"; shift 2 ;;
    --out) out_dir="${2:?--out needs a value}"; shift 2 ;;
    --results) list_results=1; shift ;;
    --oos-rom) oos_rom="${2:?--oos-rom needs a path}"; shift 2 ;;
    -*) die "unknown option $1 (see --help)" ;;
    *) [[ -z "$ref" ]] || die "only one ref allowed"; ref="$1"; shift ;;
  esac
done
[[ -n "$ref" ]] || usage 3
[[ "$remote_root" =~ ^[A-Za-z0-9_-]+(/[A-Za-z0-9_-]+)*$ ]] || die "unsafe MM_REMOTE_ROOT"
[[ "$preset" =~ ^[A-Za-z0-9_-]+$ && "${MM_CONFIG:-RelWithDebInfo}" =~ ^[A-Za-z]+$ ]] || die "invalid preset or config"
[[ "$ref" != *$'\n'* && "$ref" != *$'\r'* ]] || die "invalid ref"
for target in ${targets[@]+"${targets[@]}"}; do
  [[ "$target" =~ ^[A-Za-z0-9_][A-Za-z0-9_.+-]*$ ]] || die "invalid target"
done
repo_root="$(git rev-parse --show-toplevel)" || die "run inside a yaze checkout"
sha="$(git rev-parse --verify --quiet --end-of-options "${ref}^{commit}")" || die "unknown ref: $ref"
git cat-file -e "$sha:src/cli" 2>/dev/null || die "expected a yaze commit"
reader="$(dirname "$0")/mm_results.py"
if [[ $list_results -eq 1 ]]; then
  [[ $request_count -eq 2 ]] || die "use --results with a ref only"
  exec python3 -I "$reader" --results "$sha" "$repo_root"
fi
if [[ ${#objects[@]} -gt 0 ]]; then
  [[ ${#targets[@]} -eq 0 && $full -eq 0 && $clean -eq 0 && -z "$filter$gtest_args$oos_rom" ]] ||
    die "--object is compile-only; omit --target, --clean, tests and ROMs"
  [[ ${#objects[@]} -le 32 ]] || die "select at most 32 files per job"
  for file in "${objects[@]}"; do
    [[ "$file" =~ ^(src|test)/([a-zA-Z0-9_+.-]+/)*[a-zA-Z0-9_+.-]+\.(cc|c|cpp|cxx|h|hh|hpp|hxx|inc|inl)$ &&
       "$file" != *'/../'* && "$file" != *'/./'* && ${#file} -le 220 ]] || die "invalid project source: $file"
    [[ "$(git cat-file -t "$sha:$file" 2>/dev/null)" == blob ]] || die "file missing from $ref: $file"
  done
  # The installed runner also carries the CI selector for older checkouts.
  selector="$(dirname "$0")/windows-pr-objects.py"
  [[ -f "$selector" ]] || selector="$(dirname "$0")/../../.github/workflows/scripts/windows-pr-objects.py"
  [[ -f "$selector" ]] || die "missing Windows object selector"
  targets+=(selected-objects)
fi
job_id="$(date +%Y%m%d-%H%M%S)-$$-${RANDOM}"
if git show-ref --verify --quiet "refs/heads/$ref"; then name="$ref"
elif git show-ref --verify --quiet "refs/remotes/$ref"; then name="${ref#*/}"
else name="rev-${sha:0:12}"; fi
slug="$(printf '%s' "$name" | tr -c 'A-Za-z0-9._-' '-' | cut -c1-48)"
[[ "$slug" != . && "$slug" != .. ]] || die "invalid slug"
shared=0
if [[ -z "$out_dir" ]]; then
  shared=1
  out_dir="$(python3 -I "$reader" --directory "$sha")/$job_id"
fi
[[ ! -e "$out_dir" && ! -L "$out_dir" ]] || die "choose a new --out directory: $out_dir"
[[ "$filter" =~ ^[A-Za-z0-9_*?:./-]*$ ]] || die "filter may only use [A-Za-z0-9_*?:./-]"
gtest_args_re='^[A-Za-z0-9_=,.:/ -]*$'
[[ "$gtest_args" =~ $gtest_args_re ]] || die "gtest-args may only use [A-Za-z0-9_=,.:/ -]"
[[ "$jobs" =~ ^[0-9]*$ ]] || die "--jobs must be a number"
if [[ -n "$oos_rom" ]]; then
  [[ -f "$oos_rom" ]] || die "Oracle test fixture not found: $oos_rom"
  oos_rom_sha256="$(python3 - "$oos_rom" <<'PY'
import hashlib, sys
with open(sys.argv[1], 'rb') as source:
    print(hashlib.file_digest(source, 'sha256').hexdigest())
PY
)"
fi

# Prints FREE or BUSY for a box's build lock; UNPREPARED if build tools are missing;
# fails if the box is unreachable.
lock_state() {
  local script="\$r = Join-Path \$env:USERPROFILE '${remote_root//\//\\}'
\$ready = foreach (\$t in @(\"\$r\\tools\", (Join-Path \$env:USERPROFILE 'tools'))) { (Test-Path \"\$t\\ninja\\ninja.exe\") -and (Test-Path \"\$t\\ccache\\ccache.exe\") }
if (-not ((\$ready -contains \$true) -and (Get-Command cmake -ErrorAction SilentlyContinue))) { 'UNPREPARED'; exit }
\$p = Join-Path \$r 'build.lock'
if (-not (Test-Path \$p)) { 'FREE'; exit }
try { [IO.File]::Open(\$p, 'Open', 'ReadWrite', 'None').Close(); 'FREE' } catch { 'BUSY' }"
  ssh -o BatchMode=yes -o LogLevel=ERROR -o ConnectTimeout=5 "$1" \
    "pwsh -NoProfile -EncodedCommand $(printf '%s' "$script" | iconv -t UTF-16LE | base64 | tr -d '\n')" \
    | tr -d '\r'
}
if [[ -z "$host" ]]; then
  fallback=""
  for candidate in ${MM_HOSTS:-mm}; do
    state="$(lock_state "$candidate" 2>/dev/null)" || { echo "[mac] $candidate unreachable"; continue; }
    if [[ "$state" == UNPREPARED ]]; then echo "[mac] $candidate missing build tools (unprepared)"; continue; fi
    if [[ "$state" == FREE ]]; then host="$candidate"; break; fi
    echo "[mac] $candidate build lock busy"
    fallback="${fallback:-$candidate}"
  done
  host="${host:-$fallback}"
  [[ -n "$host" ]] || die "no ready build box reachable (${MM_HOSTS:-mm})"
fi

mode=unit
if [[ -n "$filter" || -n "$gtest_args" ]]; then mode=filter
elif [[ $full -eq 1 ]]; then mode=stable
elif [[ ${#targets[@]} -gt 0 ]]; then mode=build; fi
case "$mode" in
  unit|filter) targets+=(yaze_test_unit) ;;
  stable) targets+=(yaze_test_unit yaze_test_integration) ;;
esac

# Reserve this destination atomically. Never reuse another run's evidence.
mkdir -p -- "$(dirname "$out_dir")"
mkdir -m 700 -- "$out_dir" || die "could not reserve $out_dir"
remote_job="$remote_root/jobs/$job_id"
remote_job_win="${remote_job//\//\\}"
tmp="$(mktemp -d)"
tmp_ref="refs/mm-test/$job_id"
# shellcheck disable=SC2329
cleanup() { git update-ref -d "$tmp_ref" "$sha" 2>/dev/null || true; rm -rf -- "$tmp"; }
trap cleanup EXIT

# Windows OpenSSH + cmd.exe: strip CR/NUL, keep output streaming.
mm() { ssh -o BatchMode=yes -o LogLevel=ERROR "$host" "$@" | perl -pe 'BEGIN{$|=1} s/[\0\r]//g'; }

# 1. Ask the PC which commits it has, so the bundle carries only what is missing.
tips="$(mm "mkdir $remote_job_win 2>nul & git -C src/yaze for-each-ref --format=%(objectname) refs/heads refs/remotes refs/mm 2>nul & exit 0")" \
  || die "ssh $host failed"
have=()
while read -r obj type; do
  [[ "$type" == commit ]] && have+=("$obj")
done < <(grep -E '^[0-9a-f]{40}$' <<<"$tips" | sort -u | git cat-file --batch-check='%(objectname) %(objecttype)' || true)

bundle=""
missing="$(git rev-list --count "$sha" --not ${have[@]+"${have[@]}"} --)"
if [[ "$missing" -gt 0 ]]; then
  git update-ref "$tmp_ref" "$sha"
  git bundle create --quiet "$tmp/mm.bundle" "$tmp_ref" --not ${have[@]+"${have[@]}"}
  bundle="mm.bundle"
  echo "[mac] bundle: $missing commit(s), $(du -h "$tmp/mm.bundle" | cut -f1 | tr -d ' ')"
fi

origin="$(git remote get-url origin 2>/dev/null || true)"
[[ "$origin" =~ ^https:// ]] || origin=""
cat > "$tmp/job.txt" <<EOF
ref=$ref
sha=$sha
slug=$slug
mode=$mode
preset=$preset
config=${MM_CONFIG:-RelWithDebInfo}
targets=${targets[*]}
objects=${objects[*]-}
filter=$filter
gtest_args=$gtest_args
jobs=$jobs
clean=$clean
ccache=$ccache
bundle=$bundle
bundle_ref=${bundle:+$tmp_ref}
origin=$origin
max_worktrees=${MM_MAX_WORKTREES:-8}
lock_wait_min=${MM_LOCK_WAIT_MIN:-120}
oos_rom_sha=$oos_rom_sha256
who=$(whoami)@$(hostname -s)
EOF
files=("$(dirname "$0")/mm-build.ps1" "$(dirname "$0")/mm-queue.ps1" "$tmp/job.txt")
if [[ ${#objects[@]} -gt 0 ]]; then files+=("$selector"); fi
[[ -n "$bundle" ]] && files+=("$tmp/mm.bundle")
scp -q -o BatchMode=yes -o LogLevel=ERROR "${files[@]}" "$host:$remote_job/" || die "scp to $host failed"
if [[ -n "$oos_rom" ]]; then
  scp -q -o BatchMode=yes -o LogLevel=ERROR "$oos_rom" "$host:$remote_job/test-rom.sfc" \
    || die "Oracle fixture copy to $host failed"
fi

# 2. Sync, build and test on the PC (holds the PC-side lock).
echo "[mac] $ref -> $slug @ ${sha:0:12} on $host (mode=$mode, targets=${targets[*]})"
start=$SECONDS
set +e
mm "pwsh -NoProfile -ExecutionPolicy Bypass -File $remote_job_win\\mm-build.ps1 -JobDir $remote_job_win"
rc=$?
set -e
[[ $rc -eq 255 ]] && die "ssh $host dropped (exit 255)"

# 3. Copy results back and summarize.
if ! scp -q -r -o BatchMode=yes -o LogLevel=ERROR "$host:$remote_job/out/*" "$out_dir/"; then
  echo "[mac] receipt transfer failed for $remote_job" >&2
  if [[ $rc -eq 0 ]]; then rc=3; fi
fi
if [[ "$rc" -lt 2 ]]; then
  if ! python3 -I "$reader" "$out_dir" "$sha" "$mode" ${objects[@]+"${objects[@]}"}; then
    rc=1
  fi
fi
if [[ $shared -eq 1 && $rc -eq 0 ]]; then
  # A second checkout must not reuse a half-copied job.
  printf '%s\n' "$sha" > "$out_dir/.verified"
fi
if [[ -f "$out_dir/failure.txt" ]]; then
  echo "[mac] failure receipt: $out_dir/failure.txt"
else
  echo "[mac] results: $out_dir"
fi
echo "[mac] $( [[ $rc -eq 0 ]] && echo PASS || echo "FAIL (exit $rc)" ) in $((SECONDS - start))s"
exit "$rc"
