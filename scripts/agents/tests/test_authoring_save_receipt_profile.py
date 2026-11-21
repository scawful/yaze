import hashlib
import importlib.util
import json
from pathlib import Path
import sys
import tempfile
import unittest
from unittest import mock


SCRIPT = Path(__file__).resolve().parents[1] / "prepare_authoring_bundle_fixture.py"
SPEC = importlib.util.spec_from_file_location("save_receipt_fixture", SCRIPT)
fixture = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(fixture)

RUNNER_SPEC = importlib.util.spec_from_file_location(
    "save_receipt_runner", SCRIPT.with_name("run_authoring_save_receipt.py")
)
runner = importlib.util.module_from_spec(RUNNER_SPEC)
with (
    mock.patch.object(sys, "path", [str(SCRIPT.parent), *sys.path]),
    mock.patch.object(sys, "dont_write_bytecode", True),
):
    RUNNER_SPEC.loader.exec_module(runner)

BUILD_SCRIPT = (
    'python3 "$YAZE_PROJECT_CODE_FOLDER/Scripts/Build/authoring_bundle_build.py" '
    '--project "$YAZE_PROJECT_FILE"'
)


class SaveReceiptInventoryTest(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name).resolve()
        self.bundle = self.root / "source.yazeproj"
        self.bundle.mkdir()
        self.base_rom = self.root / "base.sfc"
        self.write_base_rom(b"\xa5" * 0x8000)
        for name, data in {
            "project.yaze": f"[build]\nbuild_script={BUILD_SCRIPT}\n".encode(),
            "assets/graphics/tiles.bin": b"tile assets",
            "project/authoring.toml": b"title = 'Fixture'\n",
            "source-native/Roms/hack_manifest.json": b"{}\n",
        }.items():
            self.write_bundle_file(name, data)

    def write_base_rom(self, data):
        self.base_rom.write_bytes(data)
        manifest = {"romChecksum": hashlib.sha1(data).hexdigest()}
        (self.bundle / "manifest.json").write_text(json.dumps(manifest), encoding="utf-8")

    def write_bundle_file(self, name, data):
        path = self.bundle / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(data)
        return path

    def inventory(self):
        return fixture.save_receipt_inventory(self.bundle, self.base_rom)

    def test_projects_selected_resources_and_pins_base_rom_bytes(self):
        self.write_bundle_file("oos168x.sfc", b"stale build")
        self.write_bundle_file("project.yaze.native-save.json", b"stale receipt")
        before = self.inventory()
        self.assertEqual(before["schema_version"], 1)
        self.assertEqual(before["profile"], "save-receipt")
        self.assertEqual(before["bundle"], str(self.bundle))
        self.assertEqual(
            before["base_rom"],
            {
                "path": str(self.base_rom),
                "sha256": hashlib.sha256(self.base_rom.read_bytes()).hexdigest(),
            },
        )
        self.assertEqual(
            set(before["files"]),
            {
                "manifest.json",
                "project.yaze",
                "assets/graphics/tiles.bin",
                "project/authoring.toml",
                "source-native/Roms/hack_manifest.json",
            },
        )
        self.assertTrue(
            {"assets", "assets/graphics", "project", "source-native/Roms"}
            <= set(before["directories"])
        )
        self.write_bundle_file("oos168x.sfc", b"another stale build")
        self.assertEqual(self.inventory(), before)
        self.write_bundle_file("assets/graphics/tiles.bin", b"edited tiles")
        self.assertNotEqual(
            self.inventory()["files"]["assets/graphics/tiles.bin"],
            before["files"]["assets/graphics/tiles.bin"],
        )

    def test_rejects_manifest_that_describes_different_rom_bytes(self):
        self.base_rom.write_bytes(b"\x5a" * 0x8000)
        with self.assertRaises(ValueError):
            self.inventory()

    def test_omits_stale_locks_in_selected_resources(self):
        before = self.inventory()
        self.write_bundle_file("assets/graphics/import.lock", b"stale lock")
        self.write_bundle_file("project/.editor.lock", b"stale editor lock")
        self.assertEqual(self.inventory(), before)

    def test_rejects_headered_and_empty_base_roms(self):
        for data in (b"\0" * 0x8200, b""):
            with self.subTest(size=len(data)):
                self.write_base_rom(data)
                with self.assertRaises(ValueError):
                    self.inventory()

    def test_rejects_symlink_in_selected_resources(self):
        (self.bundle / "assets/linked").symlink_to(self.bundle / "project",
                                                   target_is_directory=True)
        with self.assertRaisesRegex(ValueError, "symlink"):
            self.inventory()

    def test_rejects_symlink_to_base_rom(self):
        alias = self.root / "alias.sfc"
        alias.symlink_to(self.base_rom)
        with self.assertRaises(ValueError):
            fixture.save_receipt_inventory(self.bundle, alias)

    def test_rejects_rom_and_saved_receipt_inside_selected_resources(self):
        for name in ("project/edited.sfc", "project/project.yaze.native-save.json"):
            with self.subTest(name=name):
                artifact = self.write_bundle_file(name, b"stale")
                try:
                    with self.assertRaises(ValueError):
                        self.inventory()
                finally:
                    artifact.unlink()


class StagedBundleTreeTest(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name).resolve()
        self.bundle = self.root / "staged.yazeproj"
        (self.bundle / "assets").mkdir(parents=True)
        self.adapter = self.bundle / "source-native/Scripts/Build/authoring_bundle_build.py"
        self.adapter.parent.mkdir(parents=True)
        self.adapter.write_bytes(b"print('build')\n")

    def test_digest_changes_for_an_added_resource_and_an_edited_build_script(self):
        before = fixture.bundle_tree_sha256(self.bundle)
        self.assertRegex(before, r"^[0-9a-f]{64}$")
        addition = self.bundle / "assets/new-tiles.bin"
        addition.write_bytes(b"new tiles")
        self.assertNotEqual(fixture.bundle_tree_sha256(self.bundle), before)
        addition.unlink()
        self.assertEqual(fixture.bundle_tree_sha256(self.bundle), before)
        self.adapter.write_bytes(b"print('edited build')\n")
        self.assertNotEqual(fixture.bundle_tree_sha256(self.bundle), before)

    def test_rejects_a_hardlink_to_a_file_outside_the_bundle(self):
        outside = self.root / "outside.bin"
        outside.write_bytes(b"aliased outside file")
        (self.bundle / "assets/hardlink.bin").hardlink_to(outside)
        with self.assertRaises(ValueError):
            fixture.bundle_tree_sha256(self.bundle)

    def test_rejects_a_symlink_inside_the_bundle(self):
        (self.bundle / "assets/adapter.py").symlink_to(self.adapter)
        with self.assertRaisesRegex(ValueError, "symlink"):
            fixture.bundle_tree_sha256(self.bundle)


class PortableBuildScriptTest(unittest.TestCase):
    def test_preserves_the_oracle_adapter_and_explicit_feature_flags(self):
        for suffix in ("", " --enable d3_prison_sequence,sky_overworld_route --disable glade_ambush"):
            with self.subTest(suffix=suffix):
                script = BUILD_SCRIPT + suffix
                self.assertEqual(fixture.portable_build_script(script), script)

    def test_rejects_other_commands_paths_and_shell_expansion(self):
        for script in (
            "python3 other.py",
            BUILD_SCRIPT.replace("$YAZE_PROJECT_FILE", "project.yaze"),
            BUILD_SCRIPT.replace("python3", "python3 -I"),
            BUILD_SCRIPT + " ; echo extra",
            BUILD_SCRIPT + ' --enable "$(printf flag)"',
        ):
            with self.subTest(script=script):
                with self.assertRaises(ValueError):
                    fixture.portable_build_script(script)

    def test_rejects_unrecognized_options_and_malformed_feature_lists(self):
        for suffix in (
            " --extra flag",
            " --enable",
            " --enable first,,second",
            " --disable first,",
            ' --disable "flag with spaces"',
        ):
            with self.subTest(suffix=suffix):
                with self.assertRaises(ValueError):
                    fixture.portable_build_script(BUILD_SCRIPT + suffix)


class SpaceCleanupTest(unittest.TestCase):
    SPACE_UUID = "fixture-space"
    SPACE_INDEX = 5

    def slot(self, **fields):
        return {
            "uuid": self.SPACE_UUID,
            "index": self.SPACE_INDEX,
            "is-visible": False,
            "has-focus": False,
            "is-native-fullscreen": False,
            "windows": [],
            **fields,
        }

    def test_waits_for_cached_window_ids_to_clear(self):
        stale = self.slot(windows=[71])
        empty = self.slot()
        with (
            mock.patch.object(runner, "spaces", side_effect=[[stale], [empty]]),
            mock.patch.object(runner, "windows", return_value=[{"space": 1, "id": 72}]),
            mock.patch.object(runner, "time") as clock,
        ):
            clock.monotonic.return_value = 10
            self.assertEqual(runner.wait_until_space_empty(self.SPACE_UUID), empty)
            clock.sleep.assert_called_once()

    def test_refuses_visible_focused_or_fullscreen_space(self):
        for key in ("is-visible", "has-focus", "is-native-fullscreen"):
            with (
                self.subTest(key=key),
                mock.patch.object(runner, "spaces", return_value=[self.slot(**{key: True})]),
                mock.patch.object(runner, "windows", return_value=[]),
                mock.patch.object(runner, "time") as clock,
            ):
                clock.monotonic.return_value = 10
                with self.assertRaisesRegex(ValueError, "visible or active"):
                    runner.wait_until_space_empty(self.SPACE_UUID)
                clock.sleep.assert_not_called()

    def test_refuses_current_window_even_with_empty_cached_list(self):
        active = [{"space": self.SPACE_INDEX, "id": 71, "pid": 987}]
        with (
            mock.patch.object(runner, "spaces", return_value=[self.slot()]),
            mock.patch.object(runner, "windows", return_value=active),
            mock.patch.object(runner, "time") as clock,
        ):
            clock.monotonic.return_value = 10
            with self.assertRaisesRegex(ValueError, "active window"):
                runner.wait_until_space_empty(self.SPACE_UUID)
            clock.sleep.assert_not_called()

    def test_refuses_if_cached_window_ids_do_not_clear_by_deadline(self):
        stale = self.slot(windows=[71])
        with (
            mock.patch.object(runner, "spaces", return_value=[stale]),
            mock.patch.object(runner, "windows", return_value=[]),
            mock.patch.object(runner, "time") as clock,
        ):
            clock.monotonic.side_effect = [10, 12, 14]
            with self.assertRaisesRegex(ValueError, "did not settle"):
                runner.wait_until_space_empty(self.SPACE_UUID)
            clock.sleep.assert_called_once()


if __name__ == "__main__":
    unittest.main()
