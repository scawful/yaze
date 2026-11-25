#!/usr/bin/env bash
# Enforce cross-platform macOS + Linux portability invariants caught in swarm builds:
#   1. Zero unresolved git conflict markers in C++/header/test sources.
#   2. Zero uncast time_since_epoch().count() passed to absl::StrCat (macOS
#      long long / AppleClang vs Linux int64_t overload ambiguity).
#   3. yaze_dungeon_inspectors precompiled header remains guarded by if(NOT APPLE).
set -euo pipefail

repo_root=${1:-$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)}
cd "$repo_root"

# 1. Conflict markers in source/header/test trees.
if conflicts=$(grep -rnE --include='*.h' --include='*.hh' --include='*.hpp' \
    --include='*.c' --include='*.cc' --include='*.cpp' --include='*.mm' \
    --include='*.cmake' \
    '^(<{7}( |$)|={7}$|>{7}( |$))' src inc test 2>/dev/null); then
  echo "::error::Git conflict marker(s) found:"
  echo "$conflicts" | head -10
  exit 1
fi

# 2. Uncast time_since_epoch().count() inside absl::StrCat(...)
python3 - <<'PY'
import pathlib, re, sys

bad = []
pattern = re.compile(r"absl::StrCat\(([^;{}]*?time_since_epoch\(\)\.count\(\)\)*)")
cast_pattern = re.compile(
    r"static_cast<[^>]+>\(\s*[^;{}]*?time_since_epoch\(\)\.count\(\)\s*\)"
)

for root_name in ("src", "inc", "test"):
    root = pathlib.Path(root_name)
    if not root.exists():
        continue
    for path in root.rglob("*"):
        if path.suffix not in {".h", ".hh", ".hpp", ".cc", ".cpp", ".mm"}:
            continue
        text = path.read_text(encoding="utf-8", errors="replace")
        for m in pattern.finditer(text):
            snippet = m.group(0)
            if not cast_pattern.search(snippet):
                line = text.count("\n", 0, m.start()) + 1
                bad.append(f"{path}:{line}: {snippet.splitlines()[0]}")

if bad:
    print("::error::Uncast time_since_epoch().count() inside absl::StrCat():", file=sys.stderr)
    for item in bad[:10]:
        print(f"  {item}", file=sys.stderr)
    sys.exit(1)
PY

# 3. yaze_dungeon_inspectors PCH must remain guarded with if(NOT APPLE).
python3 - <<'PY'
import pathlib, re, sys

cmake = pathlib.Path("src/app/editor/editor_library.cmake")
if not cmake.is_file():
    print("::error::Missing src/app/editor/editor_library.cmake", file=sys.stderr)
    sys.exit(1)
text = cmake.read_text(encoding="utf-8")
m = re.search(
    r"if\s*\(\s*NOT\s+APPLE\s*\)\s+target_precompile_headers\s*\(\s*yaze_dungeon_inspectors\b",
    text,
)
if not m:
    print(
        "::error::target_precompile_headers(yaze_dungeon_inspectors ...) must be wrapped in if(NOT APPLE)",
        file=sys.stderr,
    )
    sys.exit(1)
PY

echo "macOS portability checks passed cleanly."
