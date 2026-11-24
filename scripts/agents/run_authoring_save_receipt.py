#!/usr/bin/env python3
"""Run the native macOS Save/reopen/Build/Run fixture on a prepared copy."""

import argparse
import configparser
import ctypes
from functools import cache
import hashlib
import importlib.util
import json
import os
from pathlib import Path, PurePosixPath
import platform
import plistlib
import re
import signal
import subprocess
import sys
import time
import uuid

sys.dont_write_bytecode = True
from prepare_authoring_bundle_fixture import bundle_tree_sha256, portable_build_script, sha256

TEST_NAME = "build_run_acceptance/normal_overworld_paint_build_run"
RUNTIME_DIRS = ("appdata", "documents", "runtime", "logs")
REDIRECTS = (
    "OOS_BASE_ROM", "OOS_BACKUP_ROOT", "OOS_BUILD_RECEIPT", "OOS_MANIFEST_ROOT",
    "OOS_MANIFEST_OUTPUT", "OOS_WATER_TABLE_ROM", "OOS_TEST_SOCKET", "OOS_ANALYZER",
    "PYTHONPATH", "PYTHONHOME", "BASH_ENV", "ENV",
)


def require(condition, message):
    if not condition:
        raise ValueError(message)


def read_json(path):
    data = json.loads(path.read_text(encoding="utf-8"))
    require(isinstance(data, dict), f"Expected JSON object: {path}")
    return data


def journal(path, value):
    temporary = path.with_suffix(path.suffix + ".pending")
    with temporary.open("x", encoding="utf-8") as stream:
        json.dump(value, stream, indent=2)
        stream.write("\n")
    temporary.replace(path)


def sha1(path):
    return hashlib.sha1(path.read_bytes()).hexdigest()


def canonical(value, *, within=None):
    path = Path(value)
    require(path.is_absolute() and path.resolve() == path,
            f"Expected canonical absolute path: {path}")
    if within is not None:
        require(path != within and path.is_relative_to(within),
                f"Path escapes fixture: {path}")
    return path


def verify_file(path, expected, *, executable=False, private=False):
    require(path.is_file() and path.resolve(strict=True) == path,
            f"Expected canonical regular file: {path}")
    if private:
        require(path.stat().st_nlink == 1, f"Fixture file aliases another path: {path}")
    if executable:
        require(os.access(path, os.X_OK), f"File is not executable: {path}")
    require(sha256(path) == expected, f"SHA-256 mismatch: {path}")


def verify_binding(binding, *, executable=False, within=None):
    path = canonical(binding["path"], within=within)
    verify_file(path, binding["sha256"], executable=executable, private=within is not None)
    return path


def resolve_reference(bundle, value):
    relative = PurePosixPath(value)
    require(not relative.is_absolute() and ".." not in relative.parts and "\\" not in value,
            f"Project reference must be relative: {value}")
    return canonical(bundle / relative, within=bundle)


class Fixture:
    """Read-only admission and paths for the single-use prepared bundle."""

    def __init__(self, data):
        self.data = data
        require(data["schema_version"] == 1 and data["profile"] == "save-receipt"
                and data["status"] == "FIXTURE_PREPARED" and data["acceptance"] == "UNRUN"
                and data["native_launched"] is False,
                "Expected a prepared, unrun Save-receipt fixture")
        self.root = canonical(data["work_dir"])
        self.bundle = canonical(data["destination"], within=self.root)
        require(self.bundle.is_dir() and self.bundle.suffix == ".yazeproj",
                "Expected an isolated .yazeproj directory")
        self.project, self.rom, self.manifest, self.producer, self.output = (
            canonical(data[key], within=self.bundle)
            for key in ("project", "rom", "manifest", "producer", "output")
        )
        require(self.project == self.bundle / "project.yaze"
                and self.rom == self.bundle / "editing.sfc"
                and self.manifest == self.bundle / "manifest.json",
                "Expected project.yaze, editing.sfc and manifest.json in the fixture")
        self.app = canonical(data["app_bundle"], within=self.root)
        self.app_name = data["app_name"]
        self.editor = canonical(data["editor"]["path"], within=self.app)
        require(self.app.name == self.app_name + ".app"
                and re.fullmatch(r"[A-Za-z0-9_-]+", self.app_name)
                and self.editor == self.app / "Contents/MacOS" / self.app_name,
                "App bundle and executable must use the unique fixture name")
        self.verifier = canonical(data["verifier"]["path"])
        self.asar = canonical(data["asar"]["path"])
        self.lease_helper = canonical(data["lease_helper"]["path"], within=self.bundle)
        require(self.lease_helper == self.bundle / "source-native/Scripts/Agents/heavy_lock.py",
                "Expected the archived Oracle heavy-lock helper")
        self.logs = self.root / "logs"
        self.phase_config = self.bundle / "build-run-native.json"
        self.save_receipt = self.project.with_suffix(".yaze.native-save.json")
        self.build_receipt = self.output.with_suffix(".build.json")
        self.scenario = data["scenario"]
        bounds = {"map_id": 192, "x": 32, "y": 32, "original_tile": 4096, "brush_id": 4096}
        for key, upper in bounds.items():
            value = self.scenario[key]
            require(type(value) is int and 0 <= value < upper, f"Scenario {key} is out of range")
        require(self.scenario["original_tile"] != self.scenario["brush_id"],
                "The scenario must paint a different tile")

    def verify_source(self):
        bindings = self.data["source_guard"]
        require(isinstance(bindings, list) and bindings, "Source guard is missing")
        for binding in bindings:
            path = canonical(binding["path"])
            require(path != self.root and not path.is_relative_to(self.root),
                    f"Source guard must point outside the fixture: {path}")
            verify_file(path, binding["sha256"])

    def verify_descriptor(self, rom_sha1):
        config = configparser.ConfigParser(interpolation=None)
        with self.project.open(encoding="utf-8") as stream:
            config.read_file(stream)
        require(config.getboolean("rom", "adopt_hash_on_open")
                and config.get("rom", "write_policy") == "block"
                and config.get("rom", "expected_hash") == rom_sha1,
                "Descriptor does not bind the expected ROM SHA-1 with auto-adoption and block policy")
        require("[Build Run acceptance]" in config["project"]["name"],
                "Project name is missing the native fixture admission marker")
        require(not config.get("build", "run_script", fallback="").strip(),
                "Fixture must use the built-in emulator")
        require(not config.getboolean("rom", "editor_control", fallback=False),
                "Fixture must have editor control disabled")
        portable_build_script(config["build"]["build_script"])
        files = config["files"]
        require(not files.get("additional_roms", "").strip(), "Alternate ROMs are unsupported")
        for _, value in files.items():
            if value:
                resolve_reference(self.bundle, value)
        require(resolve_reference(self.bundle, files["rom_filename"]) == self.rom
                and resolve_reference(self.bundle, files["native_save_producer_file"]) == self.producer
                and resolve_reference(self.bundle, files["code_folder"]) == self.bundle / "source-native"
                and resolve_reference(self.bundle, config["build"]["build_target"]) == self.output
                and self.output.parent == self.bundle / "source-native/Roms"
                and re.fullmatch(r"oos[0-9]+x\.sfc", self.output.name),
                "Descriptor inputs or Build output differ from the fixture bindings")
        lock_file = config.get("rom", "editor_lock_file", fallback="")
        if lock_file:
            resolve_reference(self.bundle, lock_file)

    def verify_intake(self):
        data = self.data
        require(data["adopt_hash_on_open"] is True and data["write_policy"] == "block",
                "Fixture must request automatic adoption with block write policy")
        for key in ("editor_commit", "oracle_commit"):
            require(re.fullmatch(r"[a-f0-9]{40}", data[key]), f"Invalid commit in {key}")
        for key in ("editor", "verifier", "asar", "lease_helper"):
            verify_binding(data[key], executable=key != "lease_helper")
        require(self.editor.stat().st_nlink == 1, "Fixture editor aliases another executable")
        info_path = canonical(self.app / "Contents/Info.plist", within=self.app)
        with info_path.open("rb") as stream:
            info = plistlib.load(stream)
        for key in ("CFBundleName", "CFBundleDisplayName", "CFBundleExecutable"):
            require(info.get(key) == self.app_name, f"Fixture app has wrong {key}")
        app_id = data["app_bundle_id"]
        suffix = hashlib.sha256(os.fsencode(self.root)).hexdigest()[:12]
        require(self.app_name == f"YazeSaveReceipt-{suffix}"
                and info.get("CFBundleIdentifier") == app_id == f"org.yaze.save-receipt.{suffix}",
                "Fixture app must use the prepared per-directory launcher identity")
        if platform.system() == "Darwin":
            command("/usr/bin/codesign", "--verify", "--deep", "--strict", str(self.app), timeout=30)
        for path, key in ((self.rom, "rom_sha256"), (self.project, "descriptor_sha256"),
                          (self.manifest, "manifest_sha256"), (self.producer, "producer_record_sha256")):
            verify_file(path, data[key], private=True)
        require(sha1(self.rom) == data["rom_sha1"]
                and read_json(self.manifest)["romChecksum"] == data["rom_sha1"],
                "Fixture manifest or editable ROM does not have the prepared SHA-1")
        self.verify_descriptor(data["rom_sha1"])
        producer = read_json(self.producer)
        require(producer["kind"] == "yaze.native_save_producer_identity.v1"
                and producer["source_head"] == data["editor_commit"]
                and producer["editor"] == data["editor"]
                and producer["verifier"] == data["verifier"],
                "Native Save producer does not match the bound editor and verifier")
        for binding in producer["source_bindings"]:
            verify_binding(binding, within=self.bundle)
        require(bundle_tree_sha256(self.bundle) == data["staged_tree_sha256"],
                "Staged fixture tree does not match the reviewed receipt")
        self.verify_source()
        paths = [self.output, self.save_receipt, self.build_receipt, self.phase_config]
        paths += [self.root / name for name in RUNTIME_DIRS]
        paths += [self.bundle / name for phase in ("edit", "reopen")
                  for name in (f"ui-window-observed-{phase}", f"native-{phase}-result.json")]
        for path in paths:
            require(not path.exists() and not path.is_symlink(), f"Fixture has prior run artifacts: {path}")


def command(*arguments, timeout=6):
    return subprocess.run(arguments, check=True, text=True, capture_output=True, timeout=timeout).stdout


def query(*arguments):
    return json.loads(command("yabai", "-m", *arguments))


def spaces():
    return query("query", "--spaces")


def windows():
    return query("query", "--windows")


def focused_spaces(snapshot):
    return [space["uuid"] for space in snapshot if space["has-focus"]]


def idle_space(space):
    return not (space["windows"] or space["is-visible"] or space["has-focus"]
                or space["is-native-fullscreen"])


@cache
def core_graphics():
    graphics = ctypes.CDLL("/System/Library/Frameworks/CoreGraphics.framework/CoreGraphics")
    graphics.CGMainDisplayID.restype = ctypes.c_uint32
    graphics.CGDisplayIsInMirrorSet.argtypes = [ctypes.c_uint32]
    graphics.CGDisplayIsInMirrorSet.restype = ctypes.c_bool
    return graphics


def display_is_dedicated(display_id):
    graphics = core_graphics()
    primary = graphics.CGMainDisplayID()
    return bool(primary and display_id != primary and not graphics.CGDisplayIsInMirrorSet(display_id))


def named_display(displays, display_uuid):
    matched = [d for d in displays if d["uuid"] == display_uuid]
    require(len(matched) == 1, "Dedicated display UUID is absent or ambiguous")
    return matched[0]


def dedicated_display(desktop, current_spaces):
    displays = query("query", "--displays")
    target = named_display(displays, desktop["display_uuid"])
    require(target["id"] == desktop["display_id"], "Physical display identity changed")
    # Arrangement indices can change when displays are rearranged or unplugged.
    require(display_is_dedicated(target["id"]), "Refusing the main or a mirrored display")
    focus = [d for d in displays if d["has-focus"]]
    require(len(focus) == 1 and focus[0]["uuid"] != target["uuid"],
            "Cannot isolate the test on a separate unfocused display")
    require(focused_spaces(current_spaces) == desktop["focus"]
            and all(s["display"] == focus[0]["index"]
                    for s in current_spaces if s["has-focus"]),
            "User focus or display arrangement changed")
    require(focus[0]["uuid"] == desktop["focused_display_uuid"],
            "The user's focused display changed")
    return target


def select_space(initial, desktop):
    target = dedicated_display(desktop, initial)
    for space in initial:
        if space["display"] == target["index"] and idle_space(space) and not space["label"]:
            return space, False
    existing = {space["uuid"] for space in initial}
    # Passing the display is essential: an unqualified --create uses user focus.
    command("yabai", "-m", "space", "--create", str(target["index"]))
    deadline = time.monotonic() + 1.5
    while True:
        current = spaces()
        target = named_display(query("query", "--displays"), desktop["display_uuid"])
        created = [space for space in current if space["display"] == target["index"]
                   and space["uuid"] not in existing]
        require(len(created) <= 1, "Cannot identify the Space created on the dedicated display")
        if created:
            # Record the created Space before checking focus again so teardown can
            # still release it if the user's focus changed during creation.
            desktop.update(uuid=created[0]["uuid"], created=True, prior_label="")
            dedicated_display(desktop, current)
            require(idle_space(created[0]) and not created[0]["label"],
                    "Created Space is visible, occupied, or already claimed")
            return created[0], True
        require(time.monotonic() < deadline, "Created Space did not appear on the dedicated display")
        time.sleep(0.1)


def checked_route(desktop, snapshot, all_windows, pid=None):
    target = dedicated_display(desktop, snapshot)
    slot = by_uuid(snapshot, desktop["uuid"])
    require(slot["display"] == target["index"] and not slot["is-visible"]
            and not slot["has-focus"] and not slot["is-native-fullscreen"],
            "Test Space is visible or left the dedicated display")
    focused = [w["id"] for w in all_windows if w["has-focus"]]
    require(focused == desktop["focused_windows"], "User window focus changed")
    owned = [w for w in all_windows if pid is not None and w["pid"] == pid]
    require(not any(w["space"] == slot["index"] and w["pid"] != pid for w in all_windows),
            "Another app entered the test Space")
    require(all(w["space"] == slot["index"] and w["display"] == target["index"]
                and w["is-floating"] and not w["has-focus"] for w in owned),
            "Owned window escaped the dedicated display or background Space")
    return slot, owned


def by_uuid(snapshot, uuid_value):
    matching = [space for space in snapshot if space["uuid"] == uuid_value]
    require(len(matching) == 1, f"Cannot identify test Space {uuid_value}")
    return matching[0]


def matching_pids(editor):
    rows = command("/bin/ps", "-ww", "-axo", "pid=,comm=").splitlines()
    pids = []
    for row in rows:
        parts = row.strip().split(maxsplit=1)
        if len(parts) == 2 and parts[1] == str(editor):
            pids.append(int(parts[0]))
    return pids


def check_playtest_idle():
    rows = command("/bin/ps", "-ww", "-axo", "comm=,args=").splitlines()
    require(not any("oos-rc-play" in row and re.search(r"(^|/)Mesen\s", row.strip())
                    for row in rows),
            "The user's oos-rc-play session is running")


def load_lease_helper(path):
    spec = importlib.util.spec_from_file_location("fixture_heavy_lock", path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    require(module.LOCK.resolve() == Path("/tmp/oos-heavy.lock").resolve(),
            "Native acceptance requires the shared oos-heavy lock")
    return module


def native_bindings(fixture, receipt):
    bindings = {}
    for entry in receipt["artifacts"]:
        role = entry["role"]
        require(role not in bindings, f"Duplicate Native Save role: {role}")
        row = dict(entry)
        try:
            path = canonical(entry["path"])
            require(path.is_relative_to(fixture.root) or path in (fixture.verifier, fixture.asar),
                    f"Native Save binding escapes the fixture: {path}")
            row.update(observed_sha256=sha256(path), observed_bytes=path.stat().st_size)
            row["matches"] = (row["observed_sha256"] == entry["sha256"]
                              and row["observed_bytes"] == entry["bytes"])
        except (OSError, ValueError) as error:
            row.update(error=str(error), matches=False)
        bindings[role] = row
    return bindings


def collect_phase(fixture, phase, proof, evidence, previous):
    data, scenario = fixture.data, fixture.scenario
    require(proof["test"] == TEST_NAME and proof["result"] == "PASS" and proof["phase"] == phase,
            "Unexpected native UI proof")
    require(proof["project"] == str(fixture.project) and proof["rom"] == str(fixture.rom)
            and proof["build_output_path"] == str(fixture.output),
            "Native UI proof refers to a different project, ROM, or Build output")
    require((proof["map_id"], proof["local_x"], proof["local_y"], proof["saved_tile"]) ==
            (scenario["map_id"], scenario["x"], scenario["y"], scenario["brush_id"])
            and proof["map_capacity"] > scenario["map_id"],
            "Native UI proof refers to the wrong map or tile edit")
    require(all(proof[key] is True for key in ("save_verified", "undo_verified", "redo_verified"))
            and "Reloaded in emulator" in proof["run_summary"],
            "Native UI proof is missing Save, Undo/Redo, or built-in Run verification")
    build = read_json(fixture.build_receipt)
    require(build["state"] in ("passed", "completed", "completed_with_gaps"),
            "Build receipt did not complete")
    for role, pin in (("z3ed", "verifier"), ("assembler", "asar")):
        tool = build["tools"][role]
        require(all(tool[field] == data[pin][field] for field in ("path", "sha256")),
                f"Build receipt names a different {role}")
    require(build["base_rom"]["path"] == str(fixture.rom)
            and build["artifacts"]["output_rom"]["path"] == str(fixture.output),
            "Build receipt names a different ROM or Build output")
    output_sha = sha256(fixture.output)
    required = [check for check in build["checks"] if check["required"]]
    require(output_sha == build["artifacts"]["output_rom"]["sha256"]
            and required and all(check["status"] == "passed" for check in required),
            "Build output hash differs or a required Build check failed")
    native = read_json(fixture.save_receipt)
    bindings = native_bindings(fixture, native)
    journal(fixture.logs / f"bindings-{phase}.json", bindings)
    drift = [role for role, row in bindings.items() if not row["matches"]]
    require(not drift, f"Native Save bindings changed: {', '.join(drift)}")
    require(native["kind"] == "yaze.native_save.v1" and native["bindings_complete"]
            and native["generation"] == 1 and native["operation_id"]
            and not native["binding_errors"],
            f"Expected one completed Native Save generation: {native['binding_errors']}")
    saved_sha, saved_sha1 = sha256(fixture.rom), sha1(fixture.rom)
    descriptor_sha, receipt_sha = sha256(fixture.project), sha256(fixture.save_receipt)
    require(saved_sha != data["rom_sha256"]
            and saved_sha == bindings["rom"]["sha256"] == build["base_rom"]["sha256"]
            == proof["rom_sha256"] == proof["loaded_rom_sha256"],
            "Saved editable ROM differs across native and Build evidence")
    require(bindings["rom"]["path"] == str(fixture.rom)
            and bindings["project"]["path"] == str(fixture.project)
            and bindings["project"]["sha256"] == descriptor_sha
            and bindings["producer"]["path"] == data["editor"]["path"]
            and bindings["producer"]["sha256"] == data["editor"]["sha256"],
            "Native Save is not bound to the expected project and editor")
    fixture.verify_descriptor(saved_sha1)
    manifest_sha1 = read_json(fixture.manifest)["romChecksum"]
    if previous is not None:
        require(evidence["pid"] != previous["pid"] and build["started_at"] != previous["build_started_at"],
                "Reopen did not prove a fresh app process and a second Build")
        require(saved_sha == previous["saved_rom_sha256"]
                and descriptor_sha == previous["descriptor_after"]
                and native["operation_id"] == previous["native_operation"]
                and receipt_sha == previous["native_receipt_sha256"]
                and output_sha == previous["output_sha256"],
                "Cold reopen or the second Build changed the saved binding or output")
        require(manifest_sha1 == saved_sha1,
                "Cold reopen did not adopt the editable ROM SHA-1 in manifest.json")
    journal(fixture.logs / f"build-{phase}.json", build)
    (fixture.logs / f"save-{phase}.json").write_bytes(fixture.save_receipt.read_bytes())
    evidence.update(
        result=proof, saved_rom_sha256=saved_sha, saved_rom_sha1=saved_sha1,
        output_sha256=output_sha, descriptor_after=descriptor_sha,
        manifest_after=sha256(fixture.manifest), manifest_rom_sha1=manifest_sha1,
        required_checks=len(required), binding_count=len(bindings), build_started_at=build["started_at"],
        native_generation=native["generation"], native_operation=native["operation_id"],
        native_receipt_sha256=receipt_sha,
    )


class EditorProcess:
    def __init__(self, editor, launcher, lease):
        self.editor = editor
        self.launcher = launcher
        self.lease = lease
        self.pid = None
        self.start = None

    def find(self):
        pids = matching_pids(self.editor)
        require(len(pids) <= 1, "More than one process uses the isolated editor executable")
        if pids and (start := self.lease.process_start(pids[0])):
            self.pid, self.start = pids[0], start
            return True
        return False

    def bind(self):
        deadline = time.monotonic() + 12
        while time.monotonic() < deadline and self.launcher.poll() is None:
            if self.find():
                return
            time.sleep(0.1)
        if self.find():
            return
        raise RuntimeError("LaunchServices did not return an isolated Yaze process")

    def alive(self):
        return self.pid is not None and self.lease.process_start(self.pid) == self.start

    def wait(self, timeout):
        status = self.launcher.wait(timeout=timeout)
        require(not self.alive(), "Launcher exited before the owned editor")
        return status

    def close(self):
        if self.pid is None and not self.find():
            try:
                self.launcher.wait(timeout=2)
            except subprocess.TimeoutExpired:
                self.launcher.terminate()
                self.launcher.wait(timeout=6)
            if not self.find():
                return {"method": "no_editor_launched", "returncode": self.launcher.returncode}
        if not self.alive():
            return {"method": "app_exit", "returncode": self.wait(6)}
        require(self.pid in matching_pids(self.editor), "Owned editor PID executable changed")
        owned = [window for window in windows() if window["pid"] == self.pid]
        if owned:
            close = subprocess.run(["yabai", "-m", "window", str(owned[0]["id"]), "--close"],
                                   capture_output=True, text=True, timeout=6)
            if close.returncode == 0:
                try:
                    return {"method": "window_close", "returncode": self.wait(10)}
                except subprocess.TimeoutExpired:
                    pass
        require(self.alive() and self.pid in matching_pids(self.editor),
                "Owned editor is no longer identifiable for cleanup")
        os.kill(self.pid, signal.SIGTERM)
        return {"method": "owned_SIGTERM", "returncode": self.wait(10)}


def launch_editor(fixture, phase, lease):
    root = fixture.root
    controlled = dict(
        YAZE_APP_DATA_DIR=str(root / "appdata"), YAZE_USER_DOCUMENTS_DIR=str(root / "documents"),
        YAZE_BUILD_RUN_ACCEPTANCE_PROJECT=str(fixture.project), SDL_MAC_BACKGROUND_APP="1",
        SDL_WINDOW_NO_ACTIVATION_WHEN_SHOWN="1", XDG_RUNTIME_DIR=str(root / "runtime"),
        TMPDIR=str(root / "runtime"), OOS_Z3ED_BIN=str(fixture.verifier), ASAR_BIN=str(fixture.asar),
        COPYFILE_DISABLE="1", PYTHONDONTWRITEBYTECODE="1", PATH=os.environ.get("PATH", os.defpath),
    )
    filtered = [key for key in os.environ if key.startswith(("YAZE_", "OOS_", "SDL_"))]
    cleared = {key: "" for key in set(filtered).union(REDIRECTS) if key not in controlled}
    env = {key: value for key, value in os.environ.items()
           if key not in cleared and key not in ("PYTHONPATH", "PYTHONHOME", "BASH_ENV", "ENV")}
    log = fixture.logs / f"app-{phase}.log"
    args = ["/usr/bin/open", "-g", "-n", "-W", "-a", str(fixture.app),
            "--stdout", str(log), "--stderr", str(log)]
    for name, value in sorted({**cleared, **controlled}.items()):
        args.extend(("--env", f"{name}={value}"))
    args.extend(("--args", f"--rom_file={fixture.project}", "--editor=Overworld",
                 "--startup_welcome=hide", "--startup_dashboard=hide",
                 "--enable_test_harness=false", "--enable_api=false",
                 "--editor_control=false", "--log_to_console=true"))
    with (fixture.logs / f"launcher-{phase}.log").open("x", encoding="utf-8") as stream:
        launcher = subprocess.Popen(args, cwd=fixture.bundle, env={**env, **controlled},
                                    stdout=stream, stderr=subprocess.STDOUT)
    return EditorProcess(fixture.editor, launcher, lease)


def run_phase(fixture, phase, desktop, lease, token, timeout, previous=None):
    check_playtest_idle()
    require(not matching_pids(fixture.editor), "The fixture app is already running")
    initial = spaces()
    slot, _ = checked_route(desktop, initial, windows())
    require(idle_space(slot) and slot["label"] == desktop["label"],
            "Cannot launch because the test Space or user focus changed")
    config = {**fixture.scenario, "phase": phase, "input_rom_sha256": fixture.data["rom_sha256"],
              "wait_for_window_observation": True}
    source_sha = sha256(fixture.rom)
    if previous is not None:
        require(source_sha == previous["saved_rom_sha256"]
                and sha256(fixture.project) == previous["descriptor_after"]
                and sha256(fixture.output) == previous["output_sha256"]
                and sha256(fixture.save_receipt) == previous["native_receipt_sha256"],
                "Saved fixture changed before cold reopen")
        config["expected_rom_sha256"] = source_sha
    journal(fixture.phase_config, config)
    evidence = {"phase": phase, "source_rom_sha256": source_sha, "observed_windows": [],
                "descriptor_before": sha256(fixture.project), "manifest_before": sha256(fixture.manifest)}
    phase_log = fixture.logs / f"owned-{phase}.json"
    journal(phase_log, evidence)
    process = launch_editor(fixture, phase, lease)
    try:
        process.bind()
        evidence.update(pid=process.pid, process_start=process.start)
        journal(phase_log, evidence)
        print(f"{phase}: launched PID {process.pid}", flush=True)
        observe_phase(fixture, phase, desktop, process, token, timeout, evidence, phase_log, previous)
    except BaseException as error:
        evidence["error"] = str(error)
        raise
    finally:
        try:
            evidence["cleanup"] = process.close()
            if process.pid is not None:
                evidence.update(pid=process.pid, process_start=process.start)
                evidence["remaining_windows"] = [window["id"] for window in windows()
                                                 if window["pid"] == process.pid]
                require(evidence["cleanup"]["method"] != "owned_SIGTERM"
                        and evidence["cleanup"]["returncode"] == 0 and not evidence["remaining_windows"],
                        f"Editor did not close normally: {evidence['cleanup']}")
        finally:
            bindings_log = fixture.logs / f"bindings-{phase}.json"
            if fixture.save_receipt.exists() and not bindings_log.exists():
                try:
                    journal(bindings_log, native_bindings(fixture, read_json(fixture.save_receipt)))
                except (OSError, ValueError, KeyError) as error:
                    evidence["binding_diagnostic_error"] = str(error)
            journal(phase_log, evidence)
    return evidence


def observe_phase(fixture, phase, desktop, process, token, timeout, evidence, phase_log, previous):
    start = time.monotonic()
    result = fixture.bundle / f"native-{phase}-result.json"
    flag = fixture.bundle / f"ui-window-observed-{phase}"
    log = fixture.logs / f"app-{phase}.log"
    next_lease_check = start
    while time.monotonic() - start < timeout:
        if time.monotonic() >= next_lease_check:
            require(any((process.lease.read_owner(slot) or {}).get("token") == token
                        for slot in process.lease.slot_paths()),
                    "Native lease changed while the fixture was running")
            next_lease_check = time.monotonic() + 1
        current = spaces()
        all_windows = windows()
        try:
            _, owned = checked_route(desktop, current, all_windows, process.pid)
        except ValueError as error:
            evidence["focus_guard"] = {"reason": str(error), "observed_focus": focused_spaces(current),
                                       "owned": [w for w in all_windows if w["pid"] == process.pid]}
            raise
        if owned:
            if not evidence["observed_windows"]:
                evidence["observed_windows"] = owned
                journal(phase_log, evidence)
                with flag.open("x", encoding="utf-8") as stream:
                    stream.write(f"{process.pid}\n")
        if result.exists():
            try:
                proof = read_json(result)
            except json.JSONDecodeError:
                time.sleep(0.15)
                continue
            require(evidence["observed_windows"], "Native result appeared before window admission")
            collect_phase(fixture, phase, proof, evidence, previous)
            print(f"{phase}: verified Save/Build/Run, ROM {evidence['output_sha256']}", flush=True)
            return
        require(evidence["observed_windows"] or time.monotonic() - start <= 38,
                "No owned native window reached the offscreen test Space")
        require(process.alive(), "The owned editor exited before emitting a native result")
        if log.is_file():
            with log.open("rb") as stream:
                stream.seek(max(0, log.stat().st_size - 20000))
                tail = stream.read()
            require(b"normal_overworld_paint_build_run test failed" not in tail
                    and b"normal_overworld_paint_build_run' (FAILED)" not in tail,
                    f"The editor reported a UI test failure: {log}")
        time.sleep(0.18)
    raise TimeoutError(f"{phase} did not emit a native result within {timeout:g}s")


def wait_until_space_empty(space_uuid):
    deadline = time.monotonic() + 3
    while True:
        slot = by_uuid(spaces(), space_uuid)
        require(not (slot["is-visible"] or slot["has-focus"] or slot["is-native-fullscreen"]),
                f"Test Space is visible or active, leaving it in place: {slot}")
        require(not any(window["space"] == slot["index"] for window in windows()),
                f"Test Space has an active window, leaving it in place: {slot}")
        if not slot["windows"]:
            return slot
        require(time.monotonic() < deadline,
                f"Window list did not settle, leaving the test Space in place: {slot}")
        time.sleep(0.15)


def clean_desktop(desktop, editor):
    label = desktop["label"]
    require(not matching_pids(editor),
            "The fixture editor is still running, leaving its rule and Space in place")
    if any(rule.get("label") == label for rule in query("rule", "--list")):
        command("yabai", "-m", "rule", "--remove", label)
    if desktop.get("uuid"):
        slot = wait_until_space_empty(desktop["uuid"])
        if slot["label"] == label or desktop["created"] and slot["label"] == desktop["prior_label"]:
            if desktop["created"]:
                for attempt in range(3):
                    result = subprocess.run(["yabai", "-m", "space", str(slot["index"]), "--destroy"],
                                            capture_output=True, text=True, timeout=6)
                    if not any(space["uuid"] == desktop["uuid"] for space in spaces()):
                        break
                    require(attempt < 2, f"The owned Space survived cleanup: {result.stderr.strip()}")
                    time.sleep(0.25)
                    slot = wait_until_space_empty(desktop["uuid"])
                    require(slot["label"] in (label, desktop["prior_label"]),
                            "The test Space label changed, leaving it in place")
            else:
                command("yabai", "-m", "space", str(slot["index"]), "--label", desktop["prior_label"])
                require(by_uuid(spaces(), slot["uuid"])["label"] == desktop["prior_label"],
                        "Could not restore the reused Space label")
        else:
            require(not desktop["created"] and slot["label"] == desktop["prior_label"],
                    "The test Space label changed, leaving it in place")
    require(not any(rule.get("label") == label for rule in query("rule", "--list")),
            "The fixture routing rule survived cleanup")


def run_native(fixture, owner, wait, timeout, display_uuid):
    require(platform.system() == "Darwin", "Native fixture execution requires macOS")
    lease = load_lease_helper(fixture.lease_helper)
    check_playtest_idle()
    token = None
    desktop = {"label": f"yaze-save-receipt-{uuid.uuid4().hex[:12]}", "display_uuid": display_uuid}
    report_path = fixture.logs / "native-run.json"
    report = {"status": "FAIL", "owner": owner, "driver_pid": os.getpid(),
              "prepared": fixture.data, "desktop": desktop}
    logs_owned = False
    try:
        token = lease.acquire(owner, "disposable Yaze Save receipt acceptance",
                              pid=os.getpid(), wait=wait, poll=3)
        require(token, "Shared native lease did not become free")
        fixture.verify_intake()
        for name in RUNTIME_DIRS:
            (fixture.root / name).mkdir()
        logs_owned = True
        journal(fixture.root / "documents/settings.json", {
            "general": {"test_mode": False, "restore_last_session": False, "autosave_enabled": False},
        })
        check_playtest_idle()
        require(not matching_pids(fixture.editor), "The fixture editor is already running")
        initial = spaces()
        desktop["focus"] = focused_spaces(initial)
        require(len(desktop["focus"]) == 1, "Cannot determine the user's focused Space")
        displays = query("query", "--displays")
        desktop["display_id"] = named_display(displays, display_uuid)["id"]
        display_focus = [d["uuid"] for d in displays if d["has-focus"]]
        require(len(display_focus) == 1, "Cannot determine the user's focused display")
        desktop["focused_display_uuid"] = display_focus[0]
        desktop["focused_windows"] = [item["id"] for item in windows() if item["has-focus"]]
        require(len(desktop["focused_windows"]) == 1, "Cannot determine the user's focused window")
        candidate, created = select_space(initial, desktop)
        desktop.update(uuid=candidate["uuid"], created=created, prior_label=candidate["label"])
        journal(report_path, report)
        current = spaces()
        slot, _ = checked_route(desktop, current, windows())
        require(idle_space(slot) and not slot["label"],
                "The selected Space is occupied, visible, labeled, or changed focus")
        command("yabai", "-m", "space", str(slot["index"]), "--label", desktop["label"])
        command("yabai", "-m", "rule", "--add", "label=" + desktop["label"],
                "app=^" + re.escape(fixture.app_name) + "$", "manage=off", "sticky=off",
                "space=" + desktop["label"])
        first = run_phase(fixture, "edit", desktop, lease, token, timeout)
        second = run_phase(fixture, "reopen", desktop, lease, token, timeout, previous=first)
        report.update(status="PASS", output_sha256=second["output_sha256"],
                      native_receipt_sha256=second["native_receipt_sha256"],
                      native_generation=second["native_generation"],
                      native_operation=second["native_operation"])
    except BaseException as error:
        report["error"] = str(error)
        raise
    finally:
        try:
            if desktop.get("uuid"):
                clean_desktop(desktop, fixture.editor)
            fixture.verify_source()
            report.update(source_hashes_verified=True, teardown_verified=True)
        except BaseException as error:
            report.update(status="FAIL", cleanup_error=str(error))
            raise
        finally:
            if token:
                deadline = time.monotonic() + 2
                report["lease_released"] = lease.release(token)
                while not report["lease_released"] and time.monotonic() < deadline:
                    time.sleep(0.1)
                    report["lease_released"] = lease.release(token)
                if not report["lease_released"]:
                    report["status"] = "FAIL"
                if logs_owned:
                    journal(report_path, report)
                require(report["lease_released"], "Could not release the owned native lease")
    return report


def handle_signal(signum, _frame):
    raise InterruptedError(f"Interrupted by signal {signum}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--receipt", type=Path, required=True)
    parser.add_argument("--receipt-sha256", required=True)
    parser.add_argument("--owner", help="task owner recorded in the shared native lease")
    parser.add_argument("--display-uuid", help="UUID of a dedicated secondary display for background tests")
    parser.add_argument("--lock-wait", type=float, default=0, help="seconds to wait for the native lease")
    parser.add_argument("--timeout", type=float, default=225, help="maximum seconds per native phase")
    parser.add_argument("--validate-only", action="store_true", help="check fixture admission without launching")
    args = parser.parse_args()
    if not args.validate_only and not (args.owner and args.display_uuid):
        parser.error("--owner and --display-uuid are required for native execution")
    try:
        require(0 <= args.lock_wait < float("inf") and 0 < args.timeout < float("inf"),
                "Timeouts must be finite and nonnegative, with a positive phase timeout")
        receipt_path = canonical(args.receipt.absolute())
        raw = receipt_path.read_bytes()
        require(hashlib.sha256(raw).hexdigest() == args.receipt_sha256,
                "Reviewed fixture receipt SHA-256 mismatch")
        fixture = Fixture(json.loads(raw))
        require(receipt_path == fixture.root / "fixture.json",
                "The fixture receipt must be work_dir/fixture.json")
        fixture.verify_intake()
        if args.validate_only:
            print(json.dumps({"status": "VALIDATED", "native_launched": False,
                              "receipt": str(receipt_path)}))
            return
        for signum in (signal.SIGINT, signal.SIGTERM):
            signal.signal(signum, handle_signal)
        result = run_native(fixture, args.owner, args.lock_wait, args.timeout, args.display_uuid)
        print(json.dumps({"status": result["status"], "native_launched": True,
                          "report": str(fixture.logs / "native-run.json")}))
    except (OSError, ValueError, TypeError, KeyError, RuntimeError, subprocess.SubprocessError,
            configparser.Error) as error:
        parser.exit(1, f"error: {error}\n")


if __name__ == "__main__":
    main()
