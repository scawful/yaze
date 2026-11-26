#!/usr/bin/env bash
set -euo pipefail

repo_root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
source_repo="${YAZE_NIGHTLY_SOURCE_REPO:-$repo_root}"

nightly_build_dir="${YAZE_NIGHTLY_BUILD_DIR:-$HOME/.yaze/nightly/local/build-nightly}"
nightly_build_type="${YAZE_NIGHTLY_BUILD_TYPE:-RelWithDebInfo}"
nightly_prefix="${YAZE_NIGHTLY_PREFIX:-$HOME/.local/yaze/nightly}"
nightly_component="${YAZE_NIGHTLY_COMPONENT:-yaze}"
nightly_bin_dir="${YAZE_NIGHTLY_BIN_DIR:-$HOME/.local/bin}"
nightly_app_dir="${YAZE_NIGHTLY_APP_DIR:-$HOME/Applications}"
nightly_app_name="${YAZE_NIGHTLY_APP_NAME:-Yaze Nightly.app}"
nightly_app_link="${YAZE_NIGHTLY_APP_LINK:-$nightly_app_dir/$nightly_app_name}"
nightly_ai_runtime="${YAZE_NIGHTLY_AI_RUNTIME:-ON}"
nightly_ai_features="${YAZE_NIGHTLY_AI_FEATURES:-$nightly_ai_runtime}"
nightly_agent_cli="${YAZE_NIGHTLY_AGENT_CLI:-ON}"
nightly_http_api="${YAZE_NIGHTLY_HTTP_API:-ON}"
nightly_prefer_system_grpc="${YAZE_NIGHTLY_PREFER_SYSTEM_GRPC:-ON}"
nightly_skip_install_rpath="${YAZE_NIGHTLY_SKIP_INSTALL_RPATH:-AUTO}"
nightly_build_jobs="${YAZE_BUILD_JOBS:-${CMAKE_BUILD_PARALLEL_LEVEL:-4}}"

if [[ "$nightly_prefer_system_grpc" == "AUTO" ]]; then
  if command -v grpc_cpp_plugin >/dev/null 2>&1 && command -v protoc >/dev/null 2>&1; then
    nightly_prefer_system_grpc="ON"
  else
    nightly_prefer_system_grpc="OFF"
  fi
elif [[ "$nightly_prefer_system_grpc" == "ON" ]]; then
  if ! command -v grpc_cpp_plugin >/dev/null 2>&1 || ! command -v protoc >/dev/null 2>&1; then
    echo "[nightly-local] System gRPC requested but protoc/grpc_cpp_plugin missing; falling back to CPM build." >&2
    nightly_prefer_system_grpc="OFF"
  fi
fi

if [[ "$nightly_skip_install_rpath" == "AUTO" ]]; then
  if [[ "$(uname -s)" == "Darwin" ]]; then
    nightly_skip_install_rpath="ON"
  else
    nightly_skip_install_rpath="OFF"
  fi
fi

verify_release_commit_consistency() {
  local target_release_dir="$1"
  local expected_commit="${2:-}"
  local target_source_repo="${3:-}"
  local expected_status="${4:-__UNCHECKED__}"

  local build_info_path="$target_release_dir/BUILD_INFO.txt"
  if [[ ! -f "$build_info_path" ]]; then
    echo "[nightly-local] Missing BUILD_INFO.txt in $target_release_dir" >&2
    return 1
  fi

  local build_commit=""
  build_commit="$(sed -n 's/^commit=//p' "$build_info_path" | head -n 1)"

  if [[ -n "$expected_commit" ]]; then
    if [[ -n "$target_source_repo" ]] &&
       git -C "$target_source_repo" rev-parse --is-inside-work-tree >/dev/null 2>&1; then
      local live_commit=""
      local live_status=""
      live_commit="$(git -C "$target_source_repo" rev-parse HEAD 2>/dev/null || true)"
      if [[ "$live_commit" != "$expected_commit" ]]; then
        echo "[nightly-local] Source repo HEAD drifted during build: expected=$expected_commit actual=$live_commit" >&2
        return 1
      fi
      if [[ "$expected_status" != "__UNCHECKED__" ]]; then
        live_status="$(git -C "$target_source_repo" status --porcelain 2>/dev/null || true)"
        if [[ "$live_status" != "$expected_status" ]]; then
          echo "[nightly-local] Source repo worktree dirtiness changed during build." >&2
          return 1
        fi
      fi
    fi

    if [[ "$build_commit" != "$expected_commit" ]]; then
      echo "[nightly-local] BUILD_INFO.txt commit mismatch: expected=$expected_commit actual=${build_commit:-<empty>}" >&2
      return 1
    fi
  fi

  local manifest_path="$target_release_dir/manifest.json"
  if [[ -f "$manifest_path" ]]; then
    local manifest_sha=""
    if command -v python3 >/dev/null 2>&1; then
      manifest_sha=$(python3 -c 'import json, sys; print(str(json.load(open(sys.argv[1])).get(sys.argv[2], "")).strip())' "$manifest_path" git_sha)
    else
      manifest_sha=$(grep 'git_sha' "$manifest_path" | head -n 1 | tr -d '\042,' | sed 's/.*git_sha[[:space:]]*:[[:space:]]*//; s/[[:space:]]//g')
    fi

    if [[ -z "$manifest_sha" || "$manifest_sha" == "unknown" ]]; then
      echo "[nightly-local] Invalid git_sha in $manifest_path: '${manifest_sha:-<empty>}'" >&2
      return 1
    fi
    if [[ -z "$build_commit" ]]; then
      echo "[nightly-local] Missing commit= in $build_info_path to verify manifest git_sha ($manifest_sha)" >&2
      return 1
    fi
    if [[ "$build_commit" != "$manifest_sha"* ]]; then
      echo "[nightly-local] Release receipt mismatch before activating current: BUILD_INFO.txt=$build_commit manifest.json=$manifest_sha ($target_release_dir)" >&2
      return 1
    fi
  fi

  return 0
}

if [[ "${1:-}" == "--verify-release" ]]; then
  if [[ $# -lt 2 || $# -gt 4 ]]; then
    echo "Usage: $0 --verify-release <release_dir> [expected_commit] [source_repo]" >&2
    exit 2
  fi
  verify_release_commit_consistency "$2" "${3:-}" "${4:-}"
  exit $?
fi

ensure_bin_dir() {
  if [[ -L "$nightly_bin_dir" ]]; then
    local target
    target="$(readlink "$nightly_bin_dir")"
    if [[ -n "$target" ]]; then
      if [[ "$target" != /* ]]; then
        target="$(dirname "$nightly_bin_dir")/$target"
      fi
      if [[ ! -d "$target" ]]; then
        mkdir -p "$target"
      fi
    fi
  fi
  mkdir -p "$nightly_bin_dir"
}

ensure_app_link() {
  if [[ "$(uname -s)" != "Darwin" ]]; then
    return
  fi
  local app_source=""
  for candidate in \
    "$release_dir/yaze.app" \
    "$release_dir/Yaze.app" \
    "$release_dir/Yaze Nightly.app"; do
    if [[ -d "$candidate" ]]; then
      app_source="$nightly_prefix/current/$(basename "$candidate")"
      break
    fi
  done
  if [[ -z "$app_source" ]]; then
    return
  fi
  mkdir -p "$nightly_app_dir"
  if [[ -e "$nightly_app_link" && ! -L "$nightly_app_link" ]]; then
    echo "[nightly-local] Refusing to replace non-symlink app path: $nightly_app_link" >&2
    return 1
  fi
  ln -sfn "$app_source" "$nightly_app_link"
}

validate_release() {
  local binary
  for binary in yaze z3ed; do
    if [[ ! -f "$release_dir/$binary" || ! -x "$release_dir/$binary" ]]; then
      echo "[nightly-local] Missing executable: $release_dir/$binary" >&2
      return 1
    fi
  done

  if [[ "$(uname -s)" == "Darwin" ]]; then
    local app_dir="$release_dir/yaze.app"
    if [[ ! -f "$app_dir/Contents/MacOS/yaze" || ! -x "$app_dir/Contents/MacOS/yaze" ]]; then
      echo "[nightly-local] Missing macOS app executable: $app_dir" >&2
      return 1
    fi
    if ! command -v codesign >/dev/null 2>&1; then
      echo "[nightly-local] codesign is required before activating a macOS nightly." >&2
      return 1
    fi
    # All installation/resource copying is complete before sealing the bundle.
    if [[ -n "${CODESIGN_IDENTITY:-}" ]]; then
      codesign --force --deep --options runtime --sign "$CODESIGN_IDENTITY" "$app_dir"
    else
      codesign --force --deep --sign - "$app_dir"
    fi
    codesign --verify --deep --strict "$app_dir"
  fi

  for binary in yaze z3ed; do
    if ! "$release_dir/$binary" --version; then
      echo "[nightly-local] Executable failed to load: $release_dir/$binary" >&2
      return 1
    fi
  done
}

activate_release() {
  local current="$nightly_prefix/current"
  if [[ -e "$current" && ! -L "$current" ]]; then
    echo "[nightly-local] Refusing to replace non-symlink current path: $current" >&2
    return 1
  fi
  local activation_dir
  activation_dir="$(mktemp -d "$nightly_prefix/.activate.XXXXXX")"
  ln -s "$release_dir" "$activation_dir/current"
  # Both forms replace the symlink itself, never a directory it points into.
  local rename_flags="-fT"
  if [[ "$(uname -s)" == "Darwin" ]]; then
    rename_flags="-fh"
  fi
  if ! mv "$rename_flags" "$activation_dir/current" "$current"; then
    rm -f "$activation_dir/current"
    rmdir "$activation_dir"
    return 1
  fi
  rmdir "$activation_dir"
}

normalize_app_bundle() {
  local app_dir=""
  if [[ -d "$release_dir/yaze.app" ]]; then
    app_dir="$release_dir/yaze.app"
  elif [[ -d "$release_dir/Yaze.app" ]]; then
    app_dir="$release_dir/Yaze.app"
    ln -sfn "Yaze.app" "$release_dir/yaze.app"
  elif [[ -d "$release_dir/Contents" ]]; then
    mkdir -p "$release_dir/yaze.app"
    mv "$release_dir/Contents" "$release_dir/yaze.app/"
    app_dir="$release_dir/yaze.app"
  fi

  if [[ -n "$app_dir" ]]; then
    local app_bin="$app_dir/Contents/MacOS/yaze"
    if [[ -x "$app_bin" ]]; then
      ln -sfn "$app_bin" "$release_dir/yaze"
    fi
  fi
}

normalize_bin_layout() {
  local binary
  for binary in yaze z3ed; do
    if [[ ! -e "$release_dir/$binary" && ! -L "$release_dir/$binary" &&
          -f "$release_dir/bin/$binary" && -x "$release_dir/bin/$binary" ]]; then
      ln -s "bin/$binary" "$release_dir/$binary"
    fi
  done
}

fallback_install() {
  echo "[nightly-local] Running fallback install copy."
  rm -rf "$release_dir/yaze.app" "$release_dir/assets"

  if [[ -d "$nightly_build_dir/bin/yaze.app" ]]; then
    cp -R "$nightly_build_dir/bin/yaze.app" "$release_dir/"
  elif [[ -f "$nightly_build_dir/bin/yaze" ]]; then
    cp -f "$nightly_build_dir/bin/yaze" "$release_dir/"
  else
    echo "[nightly-local] Missing yaze build output under $nightly_build_dir/bin" >&2
    return 1
  fi

  if [[ -f "$nightly_build_dir/bin/z3ed" ]]; then
    cp -f "$nightly_build_dir/bin/z3ed" "$release_dir/"
  elif [[ -f "$nightly_build_dir/bin/$nightly_build_type/z3ed" ]]; then
    cp -f "$nightly_build_dir/bin/$nightly_build_type/z3ed" "$release_dir/"
  else
    echo "[nightly-local] Missing z3ed build output under $nightly_build_dir/bin" >&2
    return 1
  fi

  if [[ -d "$source_repo/assets" ]]; then
    cp -R "$source_repo/assets" "$release_dir/assets"
  fi

  if [[ -f "$source_repo/README.md" ]]; then
    cp -f "$source_repo/README.md" "$release_dir/"
  fi
  if [[ -f "$source_repo/LICENSE" ]]; then
    cp -f "$source_repo/LICENSE" "$release_dir/"
  fi
  if [[ -f "$nightly_build_dir/manifest.json" ]]; then
    cp -f "$nightly_build_dir/manifest.json" "$release_dir/"
  fi
}

cmake_generator="Ninja"
if ! command -v ninja >/dev/null 2>&1; then
  cmake_generator="Unix Makefiles"
fi

mkdir -p "$nightly_build_dir"
nightly_lock_dir="$nightly_build_dir/.install-nightly.lock"
if ! mkdir "$nightly_lock_dir" 2>/dev/null; then
  lock_holder="$(cat "$nightly_lock_dir/pid" 2>/dev/null || echo unknown)"
  echo "[nightly-local] Build directory locked by another run ($lock_holder): $nightly_lock_dir" >&2
  exit 1
fi
printf 'pid=%s started_at=%s\n' "$$" "$(date -u +%Y-%m-%dT%H:%M:%SZ)" > "$nightly_lock_dir/pid"
cleanup_nightly_lock() {
  rm -f "$nightly_lock_dir/pid"
  rmdir "$nightly_lock_dir" 2>/dev/null || true
}
trap cleanup_nightly_lock EXIT INT TERM

pre_commit=""
pre_short_commit=""
pre_status=""
pre_dirty=""
if git -C "$source_repo" rev-parse --is-inside-work-tree >/dev/null 2>&1; then
  pre_commit="$(git -C "$source_repo" rev-parse HEAD 2>/dev/null || true)"
  pre_short_commit="$(git -C "$source_repo" rev-parse --short HEAD 2>/dev/null || true)"
  pre_status="$(git -C "$source_repo" status --porcelain 2>/dev/null || true)"
  if [[ -n "$pre_status" ]]; then
    pre_dirty="true"
  else
    pre_dirty="false"
  fi
fi

echo "[nightly-local] Configuring build ($cmake_generator, $nightly_build_type)"
cmake -S "$source_repo" -B "$nightly_build_dir" -G "$cmake_generator" \
  -DCMAKE_BUILD_TYPE="$nightly_build_type" \
  -DYAZE_ENABLE_GRPC=ON \
  -DYAZE_ENABLE_REMOTE_AUTOMATION=ON \
  -DYAZE_PREFER_SYSTEM_GRPC="$nightly_prefer_system_grpc" \
  -DYAZE_ENABLE_AI_RUNTIME="$nightly_ai_runtime" \
  -DYAZE_ENABLE_AI="$nightly_ai_features" \
  -DYAZE_ENABLE_AGENT_CLI="$nightly_agent_cli" \
  -DYAZE_ENABLE_HTTP_API="$nightly_http_api" \
  -DCMAKE_SKIP_INSTALL_RPATH="$nightly_skip_install_rpath" \
  -DYAZE_BUILD_TESTS=OFF

echo "[nightly-local] Building yaze + z3ed"
cmake --build "$nightly_build_dir" --config "$nightly_build_type" \
  --target yaze z3ed --parallel "$nightly_build_jobs"

stamp="$(date +%Y%m%d-%H%M%S)"
mkdir -p "$nightly_prefix/releases"
release_dir="$(mktemp -d "$nightly_prefix/releases/$stamp.XXXXXX")"

echo "[nightly-local] Installing to $release_dir"
if ! cmake --install "$nightly_build_dir" --prefix "$release_dir" --component "$nightly_component" --config "$nightly_build_type"; then
  echo "[nightly-local] cmake --install failed; attempting fallback copy." >&2
  fallback_install
fi
normalize_app_bundle
normalize_bin_layout
validate_release

commit="$pre_commit"
short_commit="$pre_short_commit"
version=""
dirty="$pre_dirty"
if [[ -f "$source_repo/VERSION" ]]; then
  version="$(tr -d ' \n' < "$source_repo/VERSION")"
fi
describe="$commit"
if [[ -n "$version" && -n "$short_commit" ]]; then
  describe="v${version}-g${short_commit}"
fi

{
  [[ -n "$commit" ]] && echo "commit=$commit"
  [[ -n "$describe" ]] && echo "describe=$describe"
  [[ -n "$version" ]] && echo "version=$version"
  [[ -n "$dirty" ]] && echo "dirty=$dirty"
  echo "source_repo=$source_repo"
  echo "build_type=$nightly_build_type"
  echo "installed_at=$(date -u +%Y-%m-%dT%H:%M:%SZ)"
} > "$release_dir/BUILD_INFO.txt"

verify_release_commit_consistency "$release_dir" "$pre_commit" "$source_repo" "$pre_status"

ensure_bin_dir

cat > "$nightly_bin_dir/yaze-nightly" <<'EOF'
#!/usr/bin/env bash
set -euo pipefail
prefix="${YAZE_NIGHTLY_PREFIX:-$HOME/.local/yaze/nightly}"
binary="$prefix/current/yaze"
build_info="$prefix/current/BUILD_INFO.txt"

resolve_app() {
  local candidate
  for candidate in \
    "$prefix/current/yaze.app/Contents/MacOS/yaze" \
    "$prefix/current/Yaze.app/Contents/MacOS/yaze" \
    "$prefix/current/Contents/MacOS/yaze"; do
    if [[ -x "$candidate" ]]; then
      echo "$candidate"
      return 0
    fi
  done
  return 1
}

if [[ -x "$binary" ]]; then
  exec "$binary" "$@"
fi

if app_bin="$(resolve_app)"; then
  exec "$app_bin" "$@"
fi

echo "[yaze-nightly] Missing install under $prefix/current. Run scripts/install-nightly-local.sh." >&2
exit 1
EOF

chmod +x "$nightly_bin_dir/yaze-nightly"

cat > "$nightly_bin_dir/yaze-nightly-grpc" <<'EOF'
#!/usr/bin/env bash
set -euo pipefail
prefix="${YAZE_NIGHTLY_PREFIX:-$HOME/.local/yaze/nightly}"
binary="$prefix/current/yaze"
build_info="$prefix/current/BUILD_INFO.txt"

resolve_app() {
  local candidate
  for candidate in \
    "$prefix/current/yaze.app/Contents/MacOS/yaze" \
    "$prefix/current/Yaze.app/Contents/MacOS/yaze" \
    "$prefix/current/Contents/MacOS/yaze"; do
    if [[ -x "$candidate" ]]; then
      echo "$candidate"
      return 0
    fi
  done
  return 1
}

if [[ -x "$binary" ]]; then
  exec "$binary" --grpc "$@"
fi

if app_bin="$(resolve_app)"; then
  exec "$app_bin" --grpc "$@"
fi

echo "[yaze-nightly-grpc] Missing install under $prefix/current. Run scripts/install-nightly-local.sh." >&2
exit 1
EOF

chmod +x "$nightly_bin_dir/yaze-nightly-grpc"

cat > "$nightly_bin_dir/z3ed-nightly" <<'EOF'
#!/usr/bin/env bash
set -euo pipefail
prefix="${YAZE_NIGHTLY_PREFIX:-$HOME/.local/yaze/nightly}"
binary="$prefix/current/z3ed"
if [[ -x "$binary" ]]; then
  exec "$binary" "$@"
fi
echo "[z3ed-nightly] Missing install under $prefix/current. Run scripts/install-nightly-local.sh." >&2
exit 1
EOF

chmod +x "$nightly_bin_dir/z3ed-nightly"

cat > "$nightly_bin_dir/yaze-mcp-nightly" <<'EOF'
#!/usr/bin/env bash
set -euo pipefail
prefix="${YAZE_NIGHTLY_PREFIX:-$HOME/.local/yaze/nightly}"
binary="$prefix/current/yaze_mcp"
if [[ -x "$binary" ]]; then
  exec "$binary" "$@"
fi
echo "[yaze-mcp-nightly] Missing install under $prefix/current. Run scripts/install-nightly-local.sh." >&2
exit 1
EOF

chmod +x "$nightly_bin_dir/yaze-mcp-nightly"

ensure_app_link
activate_release

echo "[nightly-local] Installed $describe to $release_dir"
if [[ -n "$nightly_app_link" && -L "$nightly_app_link" ]]; then
  echo "[nightly-local] macOS app link: $nightly_app_link"
fi
if ! command -v yaze-nightly >/dev/null 2>&1; then
  echo "[nightly-local] Note: $nightly_bin_dir is not on your PATH. Add it to use wrappers."
fi
echo "[nightly-local] Wrappers: $nightly_bin_dir/yaze-nightly, yaze-nightly-grpc, z3ed-nightly, yaze-mcp-nightly"
