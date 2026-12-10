# Yaze workspace kernel prototype

This standalone, headless package is an opt-in proof of the workspace transaction
boundary. Callers may add this directory as a subdirectory and link
`yaze::workspace`. It is not added to the regular editor or CLI build.

```sh
cmake -S src/workspace -B build/workspace -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build/workspace
ctest --test-dir build/workspace --output-on-failure
```

Requires C++20 and local SQLite 3.24+ development files. No vendored dependency,
runtime assets, ROM data, renderer, network, or emulator. Set
`SQLite3_INCLUDE_DIR` and `SQLite3_LIBRARY` for an isolated development sysroot.

- The caller supplies a pinned lowercase SHA-256 and owns decoding and verifying
  real input bytes. A baseline is a sparse set of known tile cells, stored once
  for each distinct digest; registering it a second time is refused. There is
  no ROM parser or storage of cartridge bytes here.
- A named variant has a stable ID, immutable baseline reference, and a monotonic
  local revision; two variants can use the same baseline without sharing edits.
  Snapshot and proposal identities are scoped to one database. Keep the entire
  variant/baseline/revision snapshot when retaining approval or undo state.
- Offer is an immutable draft and does not change the active revision. Accept
  requires the original exact snapshot and expected cell values; it never
  silently rebases a stale proposal, even when its changes are disjoint. Each
  draft or committed changeset stores one row per edited cell.
- Undo verifies both snapshots' variant and baseline, then requires that every
  target cell's last touch was the accepted revision. It creates a new inverse
  revision. An unrelated later edit can remain, but a later touch of the same
  cell blocks undo even if the value returned to its previous value.
- Use a local app-owned private directory, one connection per actor, and do not
  copy or move a live database. The package resolves a canonical filename and
  refuses existing hard-link aliases. The local ledger transaction does **not**
  publish legacy files or provide atomicity for files outside SQLite.

Tests use a synthetic sparse fixture, real independent SQLite connections, and
a deliberately failed late SQL update to verify rollback. Database reads after
closing all handles verify reopen; the same-number cross-variant Undo test
preserves each variant. GUI/CLI integration, external exporter recovery,
disjoint rebase, builds, and native gameplay are separate work.
