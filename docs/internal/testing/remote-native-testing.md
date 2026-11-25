# Remote native Yaze testing on macOS

Status: active. Applies to agent-driven visible Yaze tests, including screenshot,
manual interaction, hidden-window GUI, and remote computer-use sessions.
User policy, 2026-09-29: isolate testing in another Space and always shut down
owned test applications when finished. Leaving a test app open is not a handoff.

## 0. Screenshots without a window

To check how the UI looks, use the hidden snapshot harness before any native
window. It runs `yaze --service`: the window stays hidden, the app has no Dock
icon or menu bar, and macOS never activates it. It works on a scratch copy of
the project and never opens the live bundle.

```sh
YAZE_AGENT_BUILD_LOCAL=1 python3 scripts/agents/agent_build.py --preset mac-main --jobs 2 yaze
python3 scripts/agents/ui_snapshot.py --out build/ui-snapshots/after
python3 scripts/agents/ui_snapshot.py --yaze <before>/yaze.app --out build/ui-snapshots/before
python3 scripts/agents/ui_snapshot.py --compare build/ui-snapshots/before --out build/ui-snapshots/after2
```

The default plan captures Settings > Appearance in four themes, the activity
and status bars, and the Dungeon editor at 100% and 150% interface scale.
`--plan steps.json` runs other surfaces; the step list is in
`src/app/testing/ui_snapshot_plan.h`. The run shows the status bar and turns
on Reduced Motion in memory only (so drawers never stop mid-slide) and saves no
settings. On SDL GPU builds (mac-main) the window's Metal drawable cannot be
read back, so captures re-render the frame's ImGui draw data into an offscreen
texture. `receipt.json` records the frontmost app and Dock app list before,
during and after the run; the run fails if yaze is ever frontmost, in the
Dock, or has a visible window. The procedure below is for checks that need
real input or a visible window.

## 1. Identify and isolate the session

- Before launch, record the candidate commit, executable path/hash, bundle ID,
  app display name, disposable project/ROM paths, fixture hashes, and test owner.
- Use a task-specific verification bundle, `YAZE_APP_DATA_DIR`, and
  `YAZE_USER_DOCUMENTS_DIR`. The latter isolates `settings.json`; app data alone
  isolates the legacy INI and ImGui layout but still loads the user's JSON
  preferences from `~/Documents/Yaze`. Set both overrides before launch. Never reuse
  the user's running Yaze instance or shared project settings for automation.
- Prefer existing headless/focused tests when they answer the question. Native
  acceptance still requires the actual interaction and renderer being claimed.
- Obtain the UUID of a display dedicated to this test. Record its physical display
  ID, the focused display UUID, the user's focused Space UUID and window ID.
  Inventory displays, Spaces and windows with read-only `yabai -m query` before
  choosing a Space. The test display must be connected, secondary, unmirrored
  and different from the focused display. An unused Space on a monitoring
  display does not provide isolation. If the display is unavailable or its
  identity is ambiguous, continue with headless tests.
- Use an empty, hidden, non-fullscreen Space on that exact display. A visible
  Space may be showing monitoring tools even when another display has keyboard
  focus. Leave every display's visible Space and the user's focused window in
  place throughout the test.

## 2. Route the test in the background

Pass `--display-uuid` to the fixture runner. It resolves the display's current
arrangement index, reuses an unlabeled Space or creates one explicitly on that
display, and registers an exact-app rule before launching the fixture. A custom
runner must provide the same checks. Unqualified Space creation follows focus.

```sh
yabai -m space --create <verified-secondary-display-index>
# Re-query, match the display UUID, and identify the new hidden Space UUID.
yabai -m space <verified-new-space-index> --label <unique-test-space-label>
yabai -m rule --add label=<unique-rule-label> \
  app='^Exact Verification App Name$' manage=off sticky=off space=<unique-test-space-label>
```

Use a unique app identity and escape its name in the rule. Check every window
owned by the test PID, including tooltips, status windows, sheets and detached
panels. Before input and after every UI transition, verify their physical
display and Space, floating status and unchanged user focus. Use background
input only. On an accessibility or input timeout, a window on another display
or Space, focus drift, display disconnection, or a newly visible test Space,
stop input and run teardown immediately. Switching focus, reapplying the rule
to recover a running test, and retrying on another display can disrupt a
monitoring session. Record the exact unfinished interaction and use the existing
headless controls for the remaining checks.

## 3. Operate and collect evidence

- Use the supported computer-use tool for native UI actions, or the existing
  application/test API for supported operations. Use yabai for Space/window
  management. Do not fabricate mouse events with unrelated automation APIs.
- Re-query UI state after verified in-Space window movement, resize, docking,
  reopen, or a stale-window error. Never replay old screenshot coordinates.
- Check yabai state before diagnosing a suddenly resized, clipped, or misplaced
  viewport as an editor defect. Stop input if focus goes to another app.
- Keep original ROM/project files unchanged. Save As/reopen tests write only
  explicit disposable destinations. Preserve evidence before shutting down.
- Report source tests, hidden GUI tests, native renderer evidence, save/reopen,
  and runtime qualification separately. A launched window is not acceptance.

## 4. Mandatory teardown, including failed or interrupted tests

Testing is not finished until cleanup is verified. Do this before the final
response, a normal task handoff, or changing to a different workstream.

1. Save required test evidence and any explicitly requested disposable output.
   Quit each owned test app through its normal Quit/Close flow. Resolve unsaved
   prompts explicitly: discard only known disposable test edits. Never save
   them into the user's source ROM/project.
2. Confirm every owned PID exited and its native windows disappeared. Closing
   one detached viewport, issuing Quit, or minimizing the app is insufficient.
   Verify with read-only process/window queries. Do not call an app lookup that
   launches missing apps (such as macOS `cua.getApp`) after requesting quit; it
   can reopen the app and defeat cleanup.
   Never use `killall yaze` or broad name matching. For a hung process, reverify
   its executable/PID and task ownership; attempt targeted graceful shutdown.
   Forced termination is a cleanup failure to record, not a successful quit test.
   Do not terminate user-owned or other-agent processes.
3. Remove only this session's temporary yabai rules. Leave display, Space and
   window focus alone. Record any focus drift alongside the preflight state.
4. Destroy a Space only if this session created it, its UUID/ID still matches,
   and a fresh query confirms it is empty, hidden and unfocused. Preserve reused Spaces and
   restore their original label if temporarily changed. If the user or another
   agent placed a window there, leave it and report why cleanup was deferred.
5. Re-query processes, windows, rules and Spaces. Report cleanup status and any
   remaining resources. On a hard interruption, inspect the recorded session
   identities at the next turn and complete cleanup before launching again.

```sh
yabai -m rule --remove <unique-rule-label>
# Only after verifying session ownership, UUID/ID and emptiness:
yabai -m space --destroy <verified-live-index>
```

Do not leave the app running merely so the user can inspect it later. Preserve
screenshots/evidence and close it. An explicit user request to leave a specific
app open overrides this default; record that exception in the handoff.

## 5. Evidence record

Record the task owner, commit and executable hash, app/bundle identity, launch
PID, dedicated display UUID, original display/Space/window identity, test Space UUID/label and whether created or reused,
exact temporary rule labels, fixture hashes, test actions/results, and teardown
results. The minimum final cleanup statement is: owned apps closed; temporary
rules removed; created empty Space removed (or the exact remaining blocker).

For installed-app quit regression testing, see
`scripts/agents/test-installed-macos-quit.sh`. Follow this Space isolation policy
as well; the script's process/exit checks do not by themselves prove isolation.

## 6. Save-receipt fixture

Use the focused target to check coordinated Save and receipt handling without
opening a native window. It builds the receipt tests with the existing test
harness. The same cases continue to run in the stable suite.

```sh
scripts/agent_build.sh --preflight yaze_test_save_receipt
scripts/agent_build.sh yaze_test_save_receipt
quiet-build -- build/presets/mac-ai/bin/Debug/yaze_test_save_receipt \
  '--gtest_filter=CoordinatedSourceSaveTest.*:NativeSaveReceiptIntegrationTest.*'
```

Use the macOS fixture for normal paint, Undo, Redo, Save, a fresh editor
process, Build Project, and Run in the built-in emulator. Start with a private
Oracle authoring template, a matching unheadered editable ROM, and the exact
Yaze app and `z3ed` built from the selected Yaze commit. Set the variables
below to canonical paths and independently reviewed hashes. Use a new scratch
run directory and the full Git commit IDs. Python 3.12 or later is supported.

1. Inventory the template inputs. The profile selects `project.yaze`,
   `manifest.json`, `assets/`, `project/`, and
   `source-native/Roms/hack_manifest.json`. Its archived Oracle checkout
   supplies the compiler inputs. The base ROM's SHA-1 must match the template
   manifest. Review the inventory and retain its printed SHA-256.

   ```sh
   python3 -B scripts/agents/prepare_authoring_bundle_fixture.py save-receipt-inventory \
     --bundle "$TEMPLATE" --base-rom "$BASE_ROM" --output "$INVENTORY"
   ```

2. Stage the fixture with the reviewed inputs. The destination app gets its
   own identity and signature. The project uses the portable Oracle Build
   command and a local output. Choose a known original tile and different
   brush on the selected ROM.

   ```sh
   python3 -B scripts/agents/prepare_authoring_bundle_fixture.py prepare-save-receipt \
     --inventory "$INVENTORY" --inventory-sha256 "$INVENTORY_SHA256" \
     --work-dir "$RUN_DIR" --oracle-checkout "$ORACLE_CHECKOUT" --oracle-commit "$ORACLE_COMMIT" \
     --yaze-checkout "$YAZE_CHECKOUT" --editor-commit "$EDITOR_COMMIT" \
     --app "$CANDIDATE_APP" --editor-sha256 "$EDITOR_SHA256" \
     --cli "$Z3ED" --cli-sha256 "$CLI_SHA256" --asar "$ASAR" --asar-sha256 "$ASAR_SHA256" \
     --map-id "$MAP_ID" --x "$TILE_X" --y "$TILE_Y" \
     --original-tile "$ORIGINAL_TILE" --brush-id "$BRUSH_ID"
   ```

3. Check the printed receipt digest before launching. Add `--validate-only`
   for a read-only intake check. The native run acquires the Oracle heavy
   lease and writes evidence in `$RUN_DIR/logs`. It uses the in-app test
   engine with the gRPC harness and HTTP editor controls disabled. Use a new fixture for each
   run. Both processes must retain the same Save receipt and produce
   byte-identical Build outputs. The cold process also verifies the refreshed
   bundle checksum.

   ```sh
   python3 -B scripts/agents/run_authoring_save_receipt.py \
     --receipt "$RUN_DIR/fixture.json" --receipt-sha256 "$FIXTURE_SHA256" \
     --owner "$OWNER" --display-uuid "$DEDICATED_DISPLAY_UUID"
   ```
