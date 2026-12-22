#!/usr/bin/env bash
# Contract tests for scripts/install-nightly-local.sh receipt consistency checks.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
INSTALLER="${REPO_ROOT}/scripts/install-nightly-local.sh"

WORK_DIR="$(mktemp -d)"
trap 'rm -rf "${WORK_DIR}"' EXIT

fail() {
  echo "install-nightly-local test failed: $*" >&2
  exit 1
}

repo="${WORK_DIR}/repo"
mkdir -p "${repo}"
git -C "${repo}" init -q
git -C "${repo}" config user.email "test@example.com"
git -C "${repo}" config user.name "Test"
echo "0.8.0" > "${repo}/VERSION"
git -C "${repo}" add VERSION
git -C "${repo}" commit -q -m "initial commit"
sha1_full="$(git -C "${repo}" rev-parse HEAD)"
sha1_short="$(git -C "${repo}" rev-parse --short HEAD)"

echo "0.8.1" > "${repo}/VERSION"
git -C "${repo}" add VERSION
git -C "${repo}" commit -q -m "advance head"
sha2_full="$(git -C "${repo}" rev-parse HEAD)"

rel_ok="${WORK_DIR}/rel-ok"
mkdir -p "${rel_ok}"
cat > "${rel_ok}/BUILD_INFO.txt" <<EOF
commit=${sha2_full}
describe=v0.8.1-g$(git -C "${repo}" rev-parse --short HEAD)
version=0.8.1
dirty=false
EOF
cat > "${rel_ok}/manifest.json" <<EOF
{"name": "yaze", "git_sha": "$(git -C "${repo}" rev-parse --short HEAD)"}
EOF

"${INSTALLER}" --verify-release "${rel_ok}" "${sha2_full}" "${repo}" ||
  fail "expected matching commit, HEAD, and manifest.json to pass"

rel_mismatch="${WORK_DIR}/rel-mismatch"
mkdir -p "${rel_mismatch}"
cat > "${rel_mismatch}/BUILD_INFO.txt" <<EOF
commit=${sha2_full}
dirty=false
EOF
cat > "${rel_mismatch}/manifest.json" <<EOF
{"name": "yaze", "git_sha": "${sha1_short}"}
EOF

if "${INSTALLER}" --verify-release "${rel_mismatch}" "${sha2_full}" "${repo}" 2>/dev/null; then
  fail "expected mismatched BUILD_INFO.txt vs manifest.json git_sha to fail"
fi

if "${INSTALLER}" --verify-release "${rel_ok}" "${sha1_full}" "${repo}" 2>/dev/null; then
  fail "expected drifted repo HEAD vs pre_commit to fail"
fi

# A user can keep editing across more than one promotion. A release that is
# neither current nor previous stays available until the editor exits.
prefix="${WORK_DIR}/test channel"
mkdir -p "$prefix/releases/"{001,002,003,004}
ln -s "$prefix/releases/004" "$prefix/current"
ln -s "$prefix/releases/003" "$prefix/previous"
cp /bin/sleep "$prefix/releases/001/editor"
"$prefix/releases/001/editor" 3 &
fixture_pid=$!
YAZE_NIGHTLY_PREFIX="$prefix" "$INSTALLER" --prune 1
[[ -x "$prefix/releases/001/editor" ]] || fail "pruned an open editor"
[[ ! -d "$prefix/releases/002" ]] || fail "kept an unused release"
[[ -d "$prefix/current" && -d "$prefix/previous" ]] || fail "lost rollback"
wait "$fixture_pid"
YAZE_NIGHTLY_PREFIX="$prefix" "$INSTALLER" --prune 1
[[ ! -d "$prefix/releases/001" ]] || fail "release still pinned after exit"

echo "install_nightly_local_test: PASS (7 assertions)"
