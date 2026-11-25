#!/usr/bin/env python3
"""ui_snapshot.py pieces that need no macOS desktop or yaze build."""

import importlib.util
from pathlib import Path
import tempfile
import unittest

MODULE_PATH = Path(__file__).resolve().parents[1] / "ui_snapshot.py"
SPEC = importlib.util.spec_from_file_location("ui_snapshot", MODULE_PATH)
snap = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(snap)

PROJECT = """[files]
rom_filename=rom
code_folder=../../../../src/hobby/oracle-of-secrets
assets_folder=project

[rom]
write_policy=block
editor_lock_file=../.rom-editor.lock

[workspace]
app_data_folder=.workspace/yaze
recent_files=/live/a.yaze,/live/b.yaze

[planning]
file=/srv/context/plan.json
"""

LSAPPINFO_LIST = """ 1) "loginwindow" ASN:0x0-0x3003:
    bundleID="com.apple.loginwindow"
    pid = 408 type="UIElement" flavor=3 Version="3085.5.3"
 2) "Terminal" ASN:0x0-0x5005:
    bundleID="com.apple.Terminal"
    pid = 900 type="Foreground" flavor=3
 3) "yaze" ASN:0x0-0x9009:
    bundleID="org.halext.yaze"
    pid = 4242 type="BackgroundOnly" flavor=3
"""


def sample(front_name, front_pid, dock, apps=(), windows=None, t=0.0):
    return {"t": t, "front": {"name": front_name, "pid": front_pid,
                              "type": "Foreground"},
            "dock": sorted(dock), "apps": list(apps), "windows": windows}


class RewriteProjectTest(unittest.TestCase):
    def test_rebinds_outside_paths_lock_and_planning(self):
        live = Path("/srv/Zelda/Projects/Oracle/Oracle.yazeproj")
        text = snap.rewrite_project_text(PROJECT, live, "/scratch")
        lines = text.splitlines()
        code = next(l for l in lines if l.startswith("code_folder="))
        self.assertEqual(code, "code_folder=" + str(
            (live / "../../../../src/hobby/oracle-of-secrets").resolve()))
        self.assertIn("assets_folder=project", lines)  # inside the bundle
        self.assertIn("rom_filename=rom", lines)
        self.assertIn("editor_lock_file=/scratch/rom-editor.lock", lines)
        self.assertIn("recent_files=", lines)
        self.assertIn("file=", lines)
        self.assertIn("app_data_folder=.workspace/yaze", lines)
        self.assertIn("write_policy=block", lines)
        self.assertTrue(text.endswith("\n"))


class CopyProjectTest(unittest.TestCase):
    def test_copies_working_files_and_skips_history_and_locks(self):
        with tempfile.TemporaryDirectory() as root:
            live = Path(root) / "live" / "P.yazeproj"
            for name in ("rom", "project.yaze", "rom.pre-wave", "rom_backup_1",
                         "project.yaze.pre-x", "project.queue.private.yaze",
                         "manifest.json", "manifest.json.pre-x", ".x.lock",
                         "backups/old", "tools/bin", ".workspace/yaze/imgui.ini",
                         ".workspace/yaze/logs/yaze.log", "project/rom_table.json",
                         "source-native/Roms/oos.sym"):
                path = live / name
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_text(PROJECT if name == "project.yaze" else name)
            scratch = Path(root) / "scratch"
            scratch.mkdir()
            target, identity = snap.copy_project(live, scratch)
            copied = sorted(str(p.relative_to(target)) for p in target.rglob("*")
                            if p.is_file())
            self.assertEqual(copied, [".workspace/yaze/imgui.ini", "manifest.json",
                                      "project.yaze", "project/rom_table.json", "rom",
                                      "source-native/Roms/oos.sym"])
            self.assertEqual(set(identity), {"rom", "project.yaze"})
            self.assertIn(f"editor_lock_file={scratch / 'rom-editor.lock'}",
                          (target / "project.yaze").read_text())


class PlanTest(unittest.TestCase):
    def test_default_plan_covers_requested_surfaces(self):
        steps = snap.default_steps((1280, 800))
        captures = [s["name"] for s in steps if s["do"] == "capture"]
        for theme in snap.THEMES:
            self.assertIn(f"settings-appearance-{snap.slug(theme)}", captures)
        for name in ("activity-bar", "status-bar", "dungeon-scale-100",
                     "dungeon-scale-150"):
            self.assertIn(name, captures)
        self.assertEqual(len(captures), len(set(captures)))
        self.assertIn({"do": "window_size", "width": 1280, "height": 800}, steps)
        self.assertIn({"do": "status_bar", "show": True}, steps)
        plan = snap.build_plan("/tmp/out", steps)
        self.assertEqual(plan["schema_version"], 1)
        self.assertTrue(Path(plan["output_dir"]).is_absolute())


class LsappinfoTest(unittest.TestCase):
    def test_parses_list_and_info(self):
        apps = snap.parse_lsappinfo_list(LSAPPINFO_LIST)
        self.assertEqual([(a["name"], a["pid"], a["type"]) for a in apps],
                         [("loginwindow", 408, "UIElement"),
                          ("Terminal", 900, "Foreground"),
                          ("yaze", 4242, "BackgroundOnly")])
        info = snap.parse_lsappinfo_info(
            'ASN:0x0-0x5005:\n"LSDisplayName"="Terminal"\n"pid"=900\n'
            '"ApplicationType"="Foreground"\n')
        self.assertEqual(info, {"name": "Terminal", "pid": 900, "type": "Foreground"})


class VisibilityTest(unittest.TestCase):
    dock = [("Finder", 1), ("Terminal", 900)]

    def test_hidden_background_app_is_out_of_sight(self):
        yaze = {"name": "yaze", "pid": 4242, "type": "BackgroundOnly"}
        windows = [{"pid": 4242, "id": 7, "is-visible": False, "has-focus": False}]
        before = sample("Terminal", 900, self.dock, windows=[])
        during = [sample("Terminal", 900, self.dock, [yaze], windows, t=i)
                  for i in range(3)]
        verdict = snap.judge_visibility(before, during, before, 4242)
        self.assertTrue(verdict["out_of_sight"])
        self.assertTrue(verdict["front_unchanged"])
        self.assertTrue(verdict["dock_unchanged"])
        self.assertEqual(verdict["yaze_lsappinfo_types"], ["BackgroundOnly"])

    def test_dock_icon_focus_or_window_fails(self):
        before = sample("Terminal", 900, self.dock)
        in_dock = sample("Terminal", 900, self.dock + [("yaze", 4242)])
        front = sample("yaze", 4242, self.dock)
        shown = sample("Terminal", 900, self.dock, windows=[
            {"pid": 4242, "id": 7, "is-visible": True, "has-focus": False}])
        for during in ([in_dock], [front], [shown]):
            verdict = snap.judge_visibility(before, during, before, 4242)
            self.assertFalse(verdict["out_of_sight"], during)
        verdict = snap.judge_visibility(before, [front], before, 4242)
        self.assertFalse(verdict["front_unchanged"])
        self.assertEqual(verdict["front_sequence"], ["Terminal", "yaze", "Terminal"])


class ContactSheetTest(unittest.TestCase):
    def test_thin_bars_wrap_instead_of_shrinking(self):
        try:
            from PIL import Image
        except ImportError:
            self.skipTest("Pillow not installed")
        wide = snap.wrap_strip(Image.new("RGB", (1600, 26)), (620, 400))
        self.assertEqual(wide.size, (620, 3 * 26 + 2 * 4))
        tall = snap.wrap_strip(Image.new("RGB", (48, 1000)), (620, 400))
        self.assertEqual(tall.size, (3 * 48 + 2 * 4, 400))
        self.assertIsNone(snap.wrap_strip(Image.new("RGB", (800, 600)), (620, 400)))


class DefaultYazeTest(unittest.TestCase):
    def test_prefers_first_existing_build(self):
        with tempfile.TemporaryDirectory() as tmp:
            ui = Path(tmp) / "mac-ui/yaze.app"
            main = Path(tmp) / "mac-main/yaze.app"
            ai = Path(tmp) / "mac-ai/yaze.app"
            self.assertEqual(snap.default_yaze((ui, main, ai)), ui)
            ai.mkdir(parents=True)
            self.assertEqual(snap.default_yaze((ui, main, ai)), ai)
            main.mkdir(parents=True)
            self.assertEqual(snap.default_yaze((ui, main, ai)), main)
            ui.mkdir(parents=True)
            self.assertEqual(snap.default_yaze((ui, main, ai)), ui)

    def test_candidate_order_starts_with_mac_ui(self):
        presets = [p.parts[-4] for p in snap.YAZE_CANDIDATES]
        self.assertEqual(presets, ["mac-ui", "mac-main", "mac-ai"])


if __name__ == "__main__":
    unittest.main()
