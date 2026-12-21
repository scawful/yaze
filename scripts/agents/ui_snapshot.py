#!/usr/bin/env python3
"""Screenshot yaze UI surfaces from a hidden instance the user never sees.

Runs `yaze --service` (hidden window, no Dock icon, never activated) on a
scratch copy of a project, walks a snapshot plan inside the app, writes one
PNG per surface, contact-sheet.png and receipt.json, then quits yaze.
While yaze runs, the script samples the frontmost app and the Dock app list
(`lsappinfo`) and yabai's window list; the run fails if yaze shows up in any.

  scripts/agents/ui_snapshot.py                       # default surfaces
  scripts/agents/ui_snapshot.py --yaze OLD.app --out build/ui-snapshots/before
  scripts/agents/ui_snapshot.py --compare build/ui-snapshots/before
  scripts/agents/ui_snapshot.py --plan steps.json     # {"steps": [...]}

Plan steps are documented in src/app/testing/ui_snapshot_plan.h. The live
project bundle is only read (copied); yaze never opens it, never takes its
ROM lock, and never writes global "last project" settings.
Exit: 0 all captures out of sight, 1 capture or visibility failure, 2 setup.
"""

import argparse
import datetime as dt
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import signal
import socket
import subprocess
import sys
import tempfile
import threading
import time

ROOT = Path(__file__).resolve().parents[2]
# Lean mac-ui builds support non-gRPC ImGui Test Engine screenshots; fall back
# to mac-main and mac-ai when present.
YAZE_CANDIDATES = tuple(ROOT / f"build/presets/{preset}/bin/Debug/yaze.app"
                        for preset in ("mac-ui", "mac-main", "mac-ai"))


def default_yaze(candidates=YAZE_CANDIDATES):
    """First existing build among the candidates, else the first candidate."""
    return next((path for path in candidates if path.exists()), candidates[0])


DEFAULT_YAZE = default_yaze()
DEFAULT_PROJECT = Path.home() / "Zelda/Projects/Oracle-of-Secrets/Oracle-of-Secrets.yazeproj"
DEFAULT_ROOM = 0x88  # Goron Mines big chest chamber in the Oracle project.
SNAPSHOT_PLAN_ENV = "YAZE_UI_SNAPSHOT_PLAN"
YAZE_LOG_FAIL_MARKERS = (
    "Discarded provisional session",
    "FAILED_PRECONDITION",
)
THEMES = ("Pure Black", "Gallery Light", "Gallery Dark", "Yaze Charcoal")
# Bundle content a UI session does not read: history, other tools, and the
# live workspace (logs, proposals, native saves). Layout files come separately.
SKIP_TOP = {"backups", ".workspace", "tools", "output"}
# Top-level ROM and project backups (rom.pre-*, rom_backup_*, project.yaze.*).
SKIP_TOP_PATTERN = re.compile(r"^(rom[._]|project\..+\.yaze$|project\.yaze\.|"
                              r"manifest\.json\.)")
LAYOUT_FILES = (".workspace/yaze/imgui.ini", ".workspace/yaze/layouts")


class SetupError(Exception):
    pass


def slug(text):
    return re.sub(r"[^a-z0-9]+", "-", text.lower()).strip("-")


def default_steps(size=(1600, 1000)):
    """The standard surface set: Settings > Appearance per theme, the bars,
    and the Dungeon editor at 100% and 150% interface scale."""
    steps = [{"do": "wait_ready", "timeout_ms": 180000},
             {"do": "window_size", "width": size[0], "height": size[1]},
             {"do": "theme", "name": "Pure Black"},
             {"do": "interface_scale", "value": 1.0},
             # Scratch settings start at defaults (status bar off); show it
             # as in scawful's own settings. In memory only, never saved.
             {"do": "status_bar", "show": True},
             {"do": "wait_frames", "frames": 90},  # first room render
             {"do": "drawer", "name": "settings"},
             {"do": "capture", "name": "settings-overview-pure-black"}]
    for theme in THEMES:
        steps += [{"do": "theme", "name": theme},
                  {"do": "capture", "name": f"settings-appearance-{slug(theme)}",
                   "window": "##RightPanel"}]
    steps += [{"do": "theme", "name": "Pure Black"},
              {"do": "drawer", "name": "none"},
              {"do": "capture", "name": "activity-bar", "window": "##ActivityBar"},
              {"do": "capture", "name": "status-bar", "window": "##StatusBar"},
              {"do": "editor", "name": "Dungeon"},
              {"do": "capture", "name": "dungeon-scale-100"},
              {"do": "interface_scale", "value": 1.5},
              {"do": "wait_frames", "frames": 30},
              {"do": "capture", "name": "dungeon-scale-150"},
              {"do": "interface_scale", "value": 1.0}]
    return steps


def build_plan(out_dir, steps, settle_frames=12):
    return {"schema_version": 1, "output_dir": str(Path(out_dir).resolve()),
            "settle_frames": settle_frames, "steps": steps}


def rewrite_project_text(text, live_bundle, scratch_root):
    """Rebinds a copied project.yaze to scratch-only state.

    Relative [files] paths that leave the bundle (the code folder) become
    absolute so they still resolve; the ROM editor lock moves into scratch;
    the planning file and recent-file list are cleared.
    """
    live_bundle = Path(live_bundle)
    section = ""
    out = []
    for line in text.splitlines():
        stripped = line.strip()
        if stripped.startswith("[") and stripped.endswith("]"):
            section = stripped[1:-1]
        elif "=" in line and not stripped.startswith("#"):
            key, value = line.split("=", 1)
            key = key.strip()
            if section == "files" and value.startswith(".."):
                line = f"{key}={(live_bundle / value).resolve()}"
            elif section == "rom" and key == "editor_lock_file":
                line = f"{key}={Path(scratch_root) / 'rom-editor.lock'}"
            elif (section, key) in (("planning", "file"), ("workspace", "recent_files")):
                line = f"{key}="
        out.append(line)
    return "\n".join(out) + ("\n" if text.endswith("\n") else "")


def sha256(path):
    digest = hashlib.sha256()
    with open(path, "rb") as stream:
        for block in iter(lambda: stream.read(1 << 20), b""):
            digest.update(block)
    return digest.hexdigest()


def bundle_identity(bundle):
    return {name: sha256(bundle / name) for name in ("rom", "project.yaze")
            if (bundle / name).is_file()}


def copy_project(live_bundle, scratch_root):
    """Copies what a UI session reads into scratch_root/<name>.yazeproj."""
    live_bundle = Path(live_bundle)
    target = Path(scratch_root) / live_bundle.name

    def ignore(directory, names):
        top = Path(directory) == live_bundle
        # Lock files anywhere stay behind so the copy is never "in use".
        return {name for name in names if name in (".context", ".git") or (Path(directory) / name).is_symlink() or
                name.endswith(".lock") or
                (top and (name in SKIP_TOP or SKIP_TOP_PATTERN.match(name)))}

    for attempt in range(3):
        before = bundle_identity(live_bundle)
        if target.exists():
            shutil.rmtree(target)
        shutil.copytree(live_bundle, target, ignore=ignore, symlinks=False)
        if bundle_identity(live_bundle) == before == bundle_identity(target):
            break
        time.sleep(1)  # The owner saved mid-copy; take a consistent copy.
    else:
        raise SetupError("Project bundle kept changing while it was copied")
    for relative in LAYOUT_FILES:
        source = live_bundle / relative
        if source.is_symlink():
            continue
        if source.is_dir():
            shutil.copytree(source, target / relative, ignore=ignore)
        elif source.is_file():
            (target / relative).parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(source, target / relative)
    project_file = target / "project.yaze"
    project_file.write_text(rewrite_project_text(
        project_file.read_text(), live_bundle, scratch_root))
    return target, before


def free_port():
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as sock:
        sock.bind(("127.0.0.1", 0))
        return sock.getsockname()[1]


def run_text(command):
    try:
        return subprocess.run(command, capture_output=True, text=True,
                              timeout=10).stdout
    except (OSError, subprocess.SubprocessError):
        return ""


def parse_lsappinfo_list(text):
    """Returns [{name, pid, type}] for every app `lsappinfo list` prints."""
    apps = []
    for block in re.split(r"(?m)^\s*\d+\) (?=\")", text)[1:]:
        name = re.match(r'"([^"]*)"', block)
        pid = re.search(r"\bpid = (\d+)", block)
        kind = re.search(r'\btype="([^"]*)"', block)
        if name and pid:
            apps.append({"name": name[1], "pid": int(pid[1]),
                         "type": kind[1] if kind else ""})
    return apps


def parse_lsappinfo_info(text):
    """Parses `lsappinfo info -only name -only pid -only applicationtype`."""
    fields = {key: quoted or number for key, quoted, number in
              re.findall(r'"(\w+)"=(?:"([^"]*)"|(\d+))', text)}
    return {"name": fields.get("LSDisplayName", ""),
            "pid": int(fields["pid"]) if fields.get("pid", "").isdigit() else None,
            "type": fields.get("ApplicationType", "")}


def sample_desktop():
    """One observation of what the user sees: front app, Dock apps, windows."""
    front = parse_lsappinfo_info(run_text(
        ["lsappinfo", "info", "-only", "name", "-only", "pid", "-only",
         "applicationtype", run_text(["lsappinfo", "front"]).strip()]))
    apps = parse_lsappinfo_list(run_text(["lsappinfo", "list"]))
    dock = sorted({(app["name"], app["pid"]) for app in apps
                   if app["type"] == "Foreground"})
    windows = None
    if shutil.which("yabai"):
        try:
            windows = json.loads(run_text(["yabai", "-m", "query", "--windows"]) or "null")
        except json.JSONDecodeError:
            windows = None
    return {"t": time.time(), "front": front, "dock": dock, "apps": apps,
            "windows": windows}


class DesktopMonitor(threading.Thread):
    """Samples the desktop until stopped and records what yaze looked like."""

    def __init__(self, interval=0.5):
        super().__init__(daemon=True)
        self.interval = interval
        self.pid = None
        self.samples = []
        self.stopped = threading.Event()

    def run(self):
        while not self.stopped.is_set():
            self.samples.append(sample_desktop())
            self.stopped.wait(self.interval)

    def stop(self):
        self.stopped.set()
        self.join()


def judge_visibility(before, during, after, pid):
    """Decides whether yaze stayed out of sight and the desktop was left as is."""
    def dock_names(sample):
        return [name for name, _ in sample["dock"]]

    yaze_front = [s["t"] for s in during if s["front"]["pid"] == pid]
    yaze_dock = [s["t"] for s in during if any(p == pid for _, p in s["dock"])]
    yaze_types = sorted({app["type"] for s in during for app in s["apps"]
                         if app["pid"] == pid})
    yaze_windows = []
    for sample in during:
        for window in sample["windows"] or []:
            if window.get("pid") == pid and (window.get("is-visible") or
                                             window.get("has-focus")):
                yaze_windows.append({"t": sample["t"], "id": window.get("id"),
                                     "visible": window.get("is-visible"),
                                     "focus": window.get("has-focus")})
    fronts = []
    for sample in [before, *during, after]:
        name = sample["front"]["name"]
        if not fronts or fronts[-1] != name:
            fronts.append(name)
    docks_during = sorted({tuple(dock_names(s)) for s in during}) or [
        tuple(dock_names(before))]
    return {
        "out_of_sight": not (yaze_front or yaze_dock or yaze_windows),
        "yaze_pid": pid,
        "yaze_frontmost_samples": len(yaze_front),
        "yaze_in_dock_samples": len(yaze_dock),
        "yaze_visible_window_samples": len(yaze_windows),
        "yaze_visible_windows": yaze_windows[:10],
        "yaze_lsappinfo_types": yaze_types,
        "samples_during": len(during),
        "front_before": before["front"],
        "front_after": after["front"],
        "front_sequence": fronts,
        "front_unchanged": fronts == [before["front"]["name"]],
        "dock_before": dock_names(before),
        "dock_after": dock_names(after),
        "dock_unchanged": (dock_names(before) == dock_names(after) and
                           docks_during == [tuple(dock_names(before))]),
        "dock_variants_during": [list(names) for names in docks_during],
        "yabai_available": before["windows"] is not None,
    }


def supports_test_harness_port(executable):
    """True when the binary exposes --test_harness_port (built with gRPC)."""
    return "--test_harness_port" in run_text([str(executable), "--help"])


def supports_ui_snapshot_plan(executable):
    """True when the binary compiles in the YAZE_UI_SNAPSHOT_PLAN runner."""
    needle = SNAPSHOT_PLAN_ENV.encode("ascii")
    overlap = len(needle) - 1
    tail = b""
    with open(executable, "rb") as handle:
        while True:
            chunk = handle.read(1024 * 1024)
            if not chunk:
                return False
            window = tail + chunk
            if needle in window:
                return True
            tail = window[-overlap:] if overlap > 0 else b""


def detect_yaze_log_failure(log_path):
    """Return the first fatal startup/open failure line in yaze.log, or None."""
    path = Path(log_path)
    if not path.is_file():
        return None
    text = path.read_text(encoding="utf-8", errors="replace")
    for line in text.splitlines():
        for marker in YAZE_LOG_FAIL_MARKERS:
            if marker in line:
                return line.strip() or marker
    return None


def resolve_executable(path):
    path = Path(path).expanduser().resolve()
    if path.suffix == ".app":
        path = path / "Contents/MacOS/yaze"
    if not path.is_file() or not os.access(path, os.X_OK):
        raise SetupError(f"yaze executable not found: {path}")
    return path


def source_identity(executable):
    """Commit of the checkout the binary was built in, when it is one."""
    for parent in executable.parents:
        if (parent / ".git").exists():
            head = run_text(["git", "-C", str(parent), "rev-parse", "HEAD"]).strip()
            dirty = bool(run_text(["git", "-C", str(parent), "status", "--porcelain",
                                   "--untracked-files=no"]).strip())
            return {"checkout": str(parent), "commit": head, "dirty_tracked": dirty}
    return {}


def wrap_strip(image, box, gap=4):
    """Thin bars (status bar, activity bar) wrap at 1:1 instead of shrinking
    to an unreadable sliver: wide strips into rows, tall strips into columns."""
    from PIL import Image
    width, height = image.size
    if width > box[0] and height <= box[1] // 3:
        count = -(-width // box[0])
        if count * (height + gap) - gap <= box[1]:
            out = Image.new("RGB", (box[0], count * (height + gap) - gap), (40, 40, 46))
            for i in range(count):
                out.paste(image.crop((i * box[0], 0, min(width, (i + 1) * box[0]), height)),
                          (0, i * (height + gap)))
            return out
    if height > box[1] and width <= box[0] // 3:
        count = -(-height // box[1])
        if count * (width + gap) - gap <= box[0]:
            out = Image.new("RGB", (count * (width + gap) - gap, box[1]), (40, 40, 46))
            for i in range(count):
                out.paste(image.crop((0, i * box[1], width, min(height, (i + 1) * box[1]))),
                          (i * (width + gap), 0))
            return out
    return None


def fit(image, box):
    from PIL import Image
    wrapped = wrap_strip(image, box)
    if wrapped is not None:
        return wrapped
    scale = min(box[0] / image.width, box[1] / image.height, 2.0)
    size = (max(1, round(image.width * scale)), max(1, round(image.height * scale)))
    # Enlarged UI crops stay pixel-crisp; reduced ones are filtered.
    return image.resize(size, Image.NEAREST if scale >= 1 else Image.LANCZOS)


def label_font(size):
    from PIL import ImageFont
    for candidate in ("/System/Library/Fonts/SFNS.ttf",
                      "/System/Library/Fonts/Helvetica.ttc",
                      "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf"):
        if Path(candidate).is_file():
            try:
                return ImageFont.truetype(candidate, size)
            except OSError:
                pass
    return ImageFont.load_default()


def contact_sheet(tiles, path, title, columns=3, tile=(620, 400)):
    """tiles: [(label, [png paths side by side])]. Writes a labeled grid."""
    from PIL import Image, ImageDraw
    pad, label_h, title_h = 16, 44, 40
    per_tile = max(len(paths) for _, paths in tiles)
    cell = (tile[0] * per_tile + pad * (per_tile - 1), tile[1])
    rows = (len(tiles) + columns - 1) // columns
    sheet = Image.new("RGB", (pad + columns * (cell[0] + pad),
                              title_h + pad + rows * (cell[1] + label_h + pad)),
                      (24, 24, 27))
    draw = ImageDraw.Draw(sheet)
    draw.text((pad, 10), title, fill=(235, 235, 240), font=label_font(20))
    small = label_font(15)
    for index, (label, paths) in enumerate(tiles):
        x = pad + (index % columns) * (cell[0] + pad)
        y = title_h + pad + (index // columns) * (cell[1] + label_h + pad)
        for column, png in enumerate(paths):
            left = x + column * (tile[0] + pad)
            draw.rectangle([left, y, left + tile[0] - 1, y + tile[1] - 1],
                           fill=(40, 40, 46))
            if png is None:
                draw.text((left + 10, y + 10), "missing", fill=(240, 120, 120), font=small)
                continue
            with Image.open(png) as source:
                image = fit(source.convert("RGB"), tile)
            sheet.paste(image, (left + (tile[0] - image.width) // 2,
                                y + (tile[1] - image.height) // 2))
        for line, text in enumerate(label.split("\n")[:2]):
            draw.text((x, y + tile[1] + 4 + line * 19), text,
                      fill=(220, 220, 228) if line == 0 else (150, 150, 160), font=small)
    sheet.save(path)


def capture_label(step):
    parts = [step.get("theme", ""), f"{round(step.get('interface_scale', 1) * 100)}%"]
    if step.get("window"):
        parts.append(step["window"])
    parts.append(f"{step.get('width')}x{step.get('height')}")
    return f"{step['name']}\n" + "  ".join(p for p in parts if p)


def stop_process(process, receipt):
    """Graceful SIGTERM first; a forced kill is recorded as a cleanup failure."""
    if process.poll() is not None:
        return
    receipt["timeout"] = True
    process.send_signal(signal.SIGTERM)
    try:
        process.wait(timeout=20)
        receipt["stopped_with"] = "SIGTERM"
    except subprocess.TimeoutExpired:
        process.kill()
        process.wait(timeout=10)
        receipt["stopped_with"] = "SIGKILL (cleanup failure)"


def pid_alive(pid):
    try:
        os.kill(pid, 0)
    except ProcessLookupError:
        return False
    except PermissionError:
        return True
    return True


def run(args):
    if sys.platform != "darwin":
        raise SetupError("ui_snapshot.py drives the macOS app; run it on the Mac")
    executable = resolve_executable(args.yaze)
    if not supports_ui_snapshot_plan(executable):
        raise SetupError(
            f"{executable} lacks the {SNAPSHOT_PLAN_ENV} test-engine runner"
        )
    live_bundle = Path(args.project).expanduser().resolve()
    if not (live_bundle / "project.yaze").is_file():
        raise SetupError(f"Not a project bundle: {live_bundle}")
    stamp = dt.datetime.now(dt.timezone.utc).strftime("%Y%m%dT%H%M%SZ")
    out_dir = Path(args.out or ROOT / "build/ui-snapshots" / stamp).resolve()
    if out_dir.exists() and any(out_dir.iterdir()):
        raise SetupError(f"Output directory is not empty: {out_dir}")
    out_dir.mkdir(parents=True, exist_ok=True)
    width, height = (int(v) for v in args.size.lower().split("x"))
    if args.plan:
        custom = json.loads(Path(args.plan).read_text())
        steps = custom["steps"]
        settle = custom.get("settle_frames", 12)
    else:
        steps, settle = default_steps((width, height)), 12
    plan = build_plan(out_dir, steps, settle)
    (out_dir / "plan.json").write_text(json.dumps(plan, indent=2) + "\n")

    receipt = {"schema_version": 1, "started_utc": stamp,
               "yaze": {"executable": str(executable), "sha256": sha256(executable),
                        **source_identity(executable)},
               "project": {"live_bundle": str(live_bundle)}, "out_dir": str(out_dir)}
    scratch = Path(tempfile.mkdtemp(prefix="yaze-ui-snapshot-"))
    process = None
    monitor = DesktopMonitor(args.sample_interval)
    try:
        bundle, live_before = copy_project(live_bundle, scratch)
        receipt["project"].update({"scratch_bundle": str(bundle),
                                   "live_sha256_before": live_before})
        (scratch / "documents").mkdir()
        (scratch / "appdata").mkdir()
        ports = {"api": free_port(), "test_harness": free_port()}
        command = [str(executable), "--service", f"--api_port={ports['api']}"]
        if supports_test_harness_port(executable):
            command.append(f"--test_harness_port={ports['test_harness']}")
        command += [f"--rom_file={bundle}", "--editor=Dungeon", f"--room={args.room}",
                    "--startup_welcome=hide", "--startup_dashboard=hide",
                    f"--log_file={scratch / 'yaze.log'}"]
        env = dict(os.environ,
                   YAZE_UI_SNAPSHOT_PLAN=str(out_dir / "plan.json"),
                   YAZE_USER_DOCUMENTS_DIR=str(scratch / "documents"),
                   YAZE_APP_DATA_DIR=str(scratch / "appdata"),
                   YAZE_SKIP_GLOBAL_SETTINGS="1")
        receipt.update({"command": command, "ports": ports})

        before = sample_desktop()
        monitor.start()
        started = time.monotonic()
        yaze_log = scratch / "yaze.log"
        log_failure = None
        deadline = started + args.timeout
        with open(scratch / "stdout.log", "wb") as log:
            process = subprocess.Popen(command, env=env, cwd=scratch, stdout=log,
                                       stderr=subprocess.STDOUT,
                                       stdin=subprocess.DEVNULL,
                                       start_new_session=True)
            monitor.pid = process.pid
            receipt["pid"] = process.pid
            while True:
                log_failure = detect_yaze_log_failure(yaze_log)
                if log_failure is not None:
                    stop_process(process, receipt)
                    receipt["exit_code"] = process.returncode
                    break
                rc = process.poll()
                if rc is not None:
                    receipt["exit_code"] = rc
                    log_failure = detect_yaze_log_failure(yaze_log)
                    break
                remaining = deadline - time.monotonic()
                if remaining <= 0:
                    stop_process(process, receipt)
                    receipt["exit_code"] = process.returncode
                    break
                try:
                    receipt["exit_code"] = process.wait(
                        timeout=min(0.2, remaining))
                    log_failure = detect_yaze_log_failure(yaze_log)
                    break
                except subprocess.TimeoutExpired:
                    continue
        receipt["seconds"] = round(time.monotonic() - started, 1)
        monitor.stop()
        after = sample_desktop()
        during = list(monitor.samples)
        receipt["visibility"] = judge_visibility(before, during, after, process.pid)
        receipt["process_gone"] = not pid_alive(process.pid)
        receipt["project"]["live_sha256_after"] = bundle_identity(live_bundle)
        for name in ("yaze.log", "stdout.log"):
            if (scratch / name).is_file():
                shutil.copy2(scratch / name, out_dir / name)
        if log_failure is not None:
            receipt["result_ok"] = False
            receipt["result_error"] = log_failure
            (out_dir / "receipt.json").write_text(
                json.dumps(receipt, indent=2) + "\n")
            raise SetupError(
                f"yaze failed during startup/project open: {log_failure}")
    finally:
        if monitor.is_alive():
            monitor.stop()
        if process is not None and process.poll() is None:
            stop_process(process, receipt)
        if args.keep_scratch:
            receipt["scratch"] = str(scratch)
        else:
            shutil.rmtree(scratch, ignore_errors=True)

    result_path = out_dir / "result.json"
    result = json.loads(result_path.read_text()) if result_path.is_file() else {
        "ok": False, "error": "yaze wrote no result.json", "steps": []}
    receipt["result_ok"] = bool(result.get("ok"))
    if result.get("error"):
        receipt["result_error"] = result["error"]
    captures = [s for s in result.get("steps", []) if s.get("do") == "capture"]
    failed = [s for s in result.get("steps", []) if not s.get("ok")]
    receipt["captures"] = [{"name": s["name"], "file": s.get("file"),
                            "ok": s.get("ok"), "error": s.get("error"),
                            "width": s.get("width"), "height": s.get("height")}
                           for s in captures]
    receipt["failed_steps"] = failed
    good = [s for s in captures if s.get("ok") and s.get("file")]
    if good:
        commit = receipt["yaze"].get("commit", "")[:9] or receipt["yaze"]["sha256"][:12]
        contact_sheet([(capture_label(s), [Path(s["file"])]) for s in good],
                      out_dir / "contact-sheet.png",
                      f"yaze {commit} - hidden service-mode UI snapshots - {stamp}")
        receipt["contact_sheet"] = str(out_dir / "contact-sheet.png")
    if args.compare:
        receipt["compare_sheet"] = str(compare(Path(args.compare).resolve(), out_dir, good))
    visible = receipt["visibility"]
    receipt["ok"] = (receipt["result_ok"] and visible["out_of_sight"] and
                     receipt["process_gone"] and not receipt.get("timeout"))
    (out_dir / "receipt.json").write_text(json.dumps(receipt, indent=2) + "\n")
    print(json.dumps({
        "ok": receipt["ok"], "out_dir": str(out_dir),
        "contact_sheet": receipt.get("contact_sheet"),
        "captures": f"{len(good)}/{len(captures)}",
        "failed_steps": [f"{s['index']}:{s['do']}:{s.get('error')}" for s in failed],
        "out_of_sight": visible["out_of_sight"],
        "yaze_lsappinfo_types": visible["yaze_lsappinfo_types"],
        "front_unchanged": visible["front_unchanged"],
        "dock_unchanged": visible["dock_unchanged"],
        "seconds": receipt["seconds"]}, indent=2))
    return 0 if receipt["ok"] else 1


def compare(before_dir, after_dir, good):
    """Side-by-side sheet of same-named captures: before (left), after (right)."""
    tiles = []
    for step in good:
        name = step["name"]
        before = before_dir / f"{name}.png"
        tiles.append((f"{name}\nleft: {before_dir.name}  right: {after_dir.name}",
                      [before if before.is_file() else None, Path(step["file"])]))
    path = after_dir / "compare-sheet.png"
    contact_sheet(tiles, path, f"before {before_dir} / after {after_dir}",
                  columns=2, tile=(560, 360))
    return path


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--yaze", default=str(DEFAULT_YAZE),
                        help="yaze.app or executable (default: mac-ui, else mac-main, else mac-ai build)")
    parser.add_argument("--project", default=str(DEFAULT_PROJECT),
                        help="project bundle to copy (read only)")
    parser.add_argument("--out", help="output directory (default: build/ui-snapshots/<UTC>)")
    parser.add_argument("--plan", help='JSON file {"steps": [...], "settle_frames": N}')
    parser.add_argument("--room", type=int, default=DEFAULT_ROOM,
                        help="dungeon room opened at startup (default 0x88)")
    parser.add_argument("--size", default="1600x1000", help="hidden window size WxH")
    parser.add_argument("--compare", help="earlier run directory for a before/after sheet")
    parser.add_argument("--timeout", type=float, default=420.0)
    parser.add_argument("--sample-interval", type=float, default=0.5)
    parser.add_argument("--keep-scratch", action="store_true")
    args = parser.parse_args(argv)
    try:
        return run(args)
    except SetupError as error:
        print(f"ui_snapshot: {error}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
