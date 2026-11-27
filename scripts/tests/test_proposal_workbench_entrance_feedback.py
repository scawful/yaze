import importlib.util
import json
from pathlib import Path
import stat
import tempfile
import unittest

SPEC = importlib.util.spec_from_file_location(
    "proposal_workbench", Path(__file__).parents[1] / "proposal_workbench.py")
workbench = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(workbench)


class EntranceSlotTest(unittest.TestCase):
    def test_regular_entrance_adds_spawn_offset(self):
        # Regular 0x2B is castle entrance 0x02 at slot 50; slot 0x2B is regular 0x24.
        self.assertEqual(workbench.slot_from_regular_entrance(0x2B), 50)
        self.assertEqual(workbench.slot_from_regular_entrance(0x24), 0x2B)
        self.assertEqual(workbench.regular_entrance_from_slot(50), 0x2B)
        self.assertEqual(workbench.regular_entrance_from_slot(0x2B), 0x24)
        self.assertEqual(workbench.slot_from_regular_entrance(0), 7)
        self.assertEqual(workbench.slot_from_regular_entrance(0xFF),
                         workbench.ENTRANCE_SLOT_COUNT - 1)
        for bad in (-1, 0x100):
            with self.assertRaises(ValueError):
                workbench.slot_from_regular_entrance(bad)

    def test_spawn_points_keep_their_own_slots(self):
        for spawn in range(7):
            self.assertEqual(workbench.slot_from_spawn_point(spawn), spawn)
            self.assertIsNone(workbench.regular_entrance_from_slot(spawn))
        for bad in (-1, 7):
            with self.assertRaises(ValueError):
                workbench.slot_from_spawn_point(bad)


class EphemeralFilterTest(unittest.TestCase):
    def test_matches_native_filter(self):
        for name in (".rom-editor.lock", ".yaze-message-source-sync.lock",
                     "manifest.json", "project.yaze.native-save.json",
                     "backups/rom_backup_1795730938.sfc", "x/y.native-save.json"):
            self.assertTrue(workbench.is_ephemeral_runtime_file(name), name)
        for name in ("rom", "project.yaze", "source/sheet.bin", "source/manifest.json"):
            self.assertFalse(workbench.is_ephemeral_runtime_file(name), name)


class WorkbenchFixture(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name).resolve()
        self.project = self.root / "Original.yazeproj"
        self.project.mkdir()
        (self.project / "rom").write_bytes(bytes(range(256)))
        (self.project / "source").mkdir()
        (self.project / "source/sky.bin").write_bytes(b"original graphic")
        (self.project / "project.yaze").write_text(
            "[project]\nname=Fixture\n[files]\nrom_filename=rom\ncode_folder=source\n")
        self.out = self.root / "proposal"

    def prepare(self, domain="dungeon", target=0x25, **kwargs):
        return workbench.prepare(self.project, self.out, domain, target, "shore-04",
                                 **kwargs)


class PrepareEntranceTest(WorkbenchFixture):
    def test_regular_entrance_is_stored_as_unified_slot(self):
        packet = self.prepare(regular_entrance=0x2B)
        self.assertEqual(packet["graphics_entrance_slot"], 50)
        self.assertEqual(packet["graphics_entrance_id"], 0x2B)
        self.assertIsNone(packet["graphics_spawn_point"])
        plan = workbench.launch_plan(self.out, Path("/opt/yaze"))
        self.assertIn("--graphics_entrance=50", plan["argv"])
        self.assertIn("--open_panels=proposal.workbench", plan["argv"])
        self.assertFalse(any("dungeon.object_selector" in arg for arg in plan["argv"]))

    def test_regular_0x24_is_not_slot_0x24(self):
        packet = self.prepare(regular_entrance=0x24)
        self.assertEqual(packet["graphics_entrance_slot"], 0x2B)

    def test_spawn_points_stay_spawn_slots(self):
        packet = self.prepare(spawn_point=3)
        self.assertEqual(packet["graphics_entrance_slot"], 3)
        self.assertEqual(packet["graphics_spawn_point"], 3)
        self.assertIsNone(packet["graphics_entrance_id"])

    def test_every_spawn_point_resolves_to_its_index(self):
        for spawn in range(7):
            out = self.root / f"spawn-{spawn}"
            packet = workbench.prepare(self.project, out, "dungeon", 0x25, "spawn",
                                       spawn_point=spawn)
            self.assertEqual(packet["graphics_entrance_slot"], spawn)

    def test_selectors_are_mutually_exclusive_and_checked_before_copy(self):
        for kwargs in ({"regular_entrance": 1, "spawn_point": 1},
                       {"entrance": 5, "regular_entrance": 1},
                       {"spawn_point": 7}, {"regular_entrance": 0x100},
                       {"entrance": workbench.ENTRANCE_SLOT_COUNT}):
            with self.assertRaises(ValueError, msg=kwargs):
                self.prepare(**kwargs)
            self.assertFalse(self.out.exists())

    def test_feedback_passes_regular_id_to_z3ed(self):
        z3ed = self.root / "fake-z3ed"
        log = self.root / "z3ed-args.txt"
        z3ed.write_text(f"#!/bin/sh\necho \"$@\" >> {log}\n"
                        "echo '{\"rooms\": []}'\n")
        z3ed.chmod(z3ed.stat().st_mode | stat.S_IXUSR)
        for kwargs, expected in (({"regular_entrance": 0x2B}, "--graphics-entrance=0x2b"),
                                 ({"spawn_point": 2}, None)):
            if self.out.exists():
                import shutil
                shutil.rmtree(self.out)
            log.unlink(missing_ok=True)
            self.prepare(**kwargs)
            rom = self.out / "Draft.yazeproj/rom"
            data = bytearray(rom.read_bytes())
            data[1] ^= 0xFF
            rom.write_bytes(data)
            result = workbench.feedback(self.out, z3ed)
            self.assertEqual(result["semantic_diff"]["status"], "compared")
            args = log.read_text()
            if expected:
                self.assertIn(expected, args)
            else:
                self.assertNotIn("--graphics-entrance", args)


class FeedbackSurfaceTest(WorkbenchFixture):
    def test_ephemeral_runtime_files_route_to_ephemeral_changed_files(self):
        self.prepare(regular_entrance=0x2B)
        draft = self.out / "Draft.yazeproj"
        (draft / ".rom-editor.lock").write_text('{"pid":1}')
        (draft / ".yaze-message-source-sync.lock").write_text("lock")
        (draft / "manifest.json").write_text('{"version":1}')
        (draft / "project.yaze.native-save.json").write_text('{"gen":1}')
        (draft / "backups").mkdir()
        (draft / "backups/rom_backup_1.sfc").write_text("backup")
        (draft / "source/manifest.json").write_text("{}")
        (draft / "source/sky.bin").write_bytes(b"revised graphic")
        result = workbench.feedback(self.out)
        self.assertEqual({c["path"] for c in result["changed_files"]},
                         {"source/manifest.json", "source/sky.bin"})
        self.assertEqual({c["path"] for c in result["ephemeral_changed_files"]},
                         {".rom-editor.lock", ".yaze-message-source-sync.lock",
                          "manifest.json", "project.yaze.native-save.json",
                          "backups/rom_backup_1.sfc"})

    def test_saved_feedback_and_note_draft_are_surfaced(self):
        self.prepare(regular_entrance=0x2B)
        self.assertEqual(workbench.feedback(self.out)["saved_feedback"], [])
        self.assertIsNone(workbench.feedback(self.out)["note_draft"])
        saved = {"schema": "yaze.proposal-feedback.v1", "note": "moved the water gate",
                 "edited_rom_sha256": "ab" * 32, "rom_changed_bytes": 2,
                 "changed_files": [{"path": "rom"}],
                 "ephemeral_changed_files": [{"path": "manifest.json"}, {"path": "b"}],
                 "semantic_diff": {"status": "compared"}}
        (self.out / "feedback-100.json").write_text(json.dumps(saved))
        (self.out / "feedback-200.json").write_text("not json")
        (self.out / "note-draft.txt").write_text("unsent thoughts")
        result = workbench.feedback(self.out)
        first, second = result["saved_feedback"]
        self.assertEqual((first["path"], first["status"]), ("feedback-100.json", "ok"))
        self.assertEqual(first["note"], "moved the water gate")
        self.assertEqual(first["changed_file_count"], 1)
        self.assertEqual(first["ephemeral_file_count"], 2)
        self.assertEqual(first["semantic_diff_status"], "compared")
        self.assertEqual((second["path"], second["status"]), ("feedback-200.json", "unreadable"))
        self.assertEqual(result["note_draft"],
                         {"path": "note-draft.txt", "status": "ok", "text": "unsent thoughts"})
        self.assertEqual(result["graphics_entrance_slot"], 50)


if __name__ == "__main__":
    unittest.main()
