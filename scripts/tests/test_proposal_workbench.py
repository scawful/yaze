import importlib.util
import hashlib
import io
import json
from pathlib import Path
import subprocess
import tempfile
import unittest
from unittest import mock

SPEC = importlib.util.spec_from_file_location(
    "proposal_workbench", Path(__file__).parents[1] / "proposal_workbench.py")
workbench = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(workbench)


class ProposalWorkbenchTest(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name).resolve()
        self.project = self.root / "Original.yazeproj"
        self.project.mkdir()
        (self.project / "rom").write_bytes(bytes(range(256)))
        (self.project / "source").mkdir()
        (self.project / "source/sky.bin").write_bytes(b"original graphic")
        (self.project / "built.sfc").write_bytes(b"stale build")
        (self.project / "project.yaze.native-save.json").write_text('{"old":true}')
        self.text = (
            "# preserve comments\n[project]\nname=Fixture\n"
            "[files]\nrom_filename=rom\ncode_folder=source\n"
            "[build]\nbuild_script=python3 $YAZE_PROJECT_CODE_FOLDER/build.py\n"
            f"build_target={self.project}/built.sfc\n"
            "[workspace]\nrecent_files=/shared/main.yaze\n"
            "[planning]\nfile=/shared/live-plan.json\n"
            "[resource_labels.room]\n37=Water control\n")
        (self.project / "project.yaze").write_text(self.text)
        self.out = self.root / "proposal"

    def prepare(self, domain="overworld", target=160, entrance=None):
        return workbench.prepare(self.project, self.out, domain, target,
                                 "shore-04", entrance)

    def test_overworld_source_graphics_and_original_survive_edit(self):
        before = workbench.inventory(self.project)
        self.prepare()
        draft = self.out / "Draft.yazeproj"
        (draft / "source/sky.bin").write_bytes(b"revised graphic")
        data = bytearray((draft / "rom").read_bytes())
        data[32:34] = b"ab"
        (draft / "rom").write_bytes(data)
        result = workbench.feedback(self.out)
        self.assertEqual(result["rom_changed_spans"], [{"offset": 32, "length": 2}])
        self.assertEqual({r["path"] for r in result["changed_files"]},
                         {"rom", "source/sky.bin"})
        self.assertEqual(workbench.inventory(self.project), before)
        self.assertEqual((self.out / "baseline-files/source/sky.bin").read_bytes(),
                         b"original graphic")
        self.assertNotEqual((draft / "rom").stat().st_ino,
                            (self.project / "rom").stat().st_ino)

    def test_preview_area_metadata_and_transfers_are_snapshotted(self):
        preview = self.project / "preview"
        area = preview / "cove"
        area.mkdir(parents=True)
        metadata = area / "metadata.json"
        transfer = area / "tiles.4bpp"
        transfer.write_bytes(bytes(32))
        (preview / "manifest.json").write_text(json.dumps({"areas": [{
            "metadata_path": "cove/metadata.json",
            "transfers": [{"path": "cove/tiles.4bpp"}],
        }]}))
        (self.project / "project.yaze").write_text(self.text.replace(
            "code_folder=source", "code_folder=source\noverworld_graphics_preview=preview/manifest.json"))

        with self.assertRaisesRegex(ValueError, "Missing graphics preview input: .*metadata.json"):
            self.prepare()
        self.assertFalse(self.out.exists())

        metadata.write_text('{"palette": null}')
        self.prepare()
        for source in (metadata, transfer):
            relative = source.relative_to(self.project)
            self.assertEqual((self.out / "Draft.yazeproj" / relative).read_bytes(), source.read_bytes())
            self.assertEqual((self.out / "baseline-files" / relative).read_bytes(), source.read_bytes())

    def test_dungeon_uses_explicit_room_and_entrance(self):
        self.prepare("dungeon", 0x25, 0x31)
        plan = workbench.launch_plan(self.out, Path("/opt/yaze"))
        self.assertIn("--room=37", plan["argv"])
        self.assertIn("--graphics_entrance=49", plan["argv"])
        self.assertIn("--editor=Dungeon", plan["argv"])
        self.assertIn("--startup_welcome=hide", plan["argv"])
        self.assertIn("--startup_dashboard=hide", plan["argv"])
        self.assertIn("--startup_sidebar=hide", plan["argv"])
        self.assertIn("--open_panels=proposal.workbench", plan["argv"])
        self.assertNotIn("--open_panels=dungeon.object_selector,proposal.workbench",
                         plan["argv"])
        self.assertNotIn("--open_panels=dungeon.workbench,proposal.workbench",
                         plan["argv"])
        self.assertNotIn("--map=37", plan["argv"])
        self.assertEqual(workbench.feedback(self.out)["domain"], "dungeon")

    def test_dungeon_requires_graphics_context(self):
        with self.assertRaisesRegex(ValueError, "explicit graphics entrance"):
            self.prepare("dungeon", 0x25)
        self.assertFalse(self.out.exists())

    def test_external_editing_target_refused_before_copy(self):
        (self.project / "project.yaze").write_text(
            self.text.replace("rom_filename=rom", "rom_filename=../Main.sfc"))
        with self.assertRaisesRegex(ValueError, "escapes"):
            self.prepare()
        self.assertFalse(self.out.exists())

    def test_external_build_target_refused(self):
        (self.project / "project.yaze").write_text(
            self.text.replace(str(self.project / "built.sfc"), "/shared/Main.sfc"))
        with self.assertRaisesRegex(ValueError, "escapes"):
            self.prepare()

    def test_symlink_cannot_alias_shared_asset(self):
        (self.project / "source/alias").symlink_to(self.project / "rom")
        with self.assertRaisesRegex(ValueError, "Symlink"):
            self.prepare()

    def test_shared_working_tree_and_declared_assets_get_private_bindings(self):
        shared = self.root / "code"
        shared.mkdir()
        subprocess.run(["git", "init", "-q", shared], check=True)
        entry = shared / "main.asm"
        entry.write_text("saved version")
        subprocess.run(["git", "-C", shared, "add", entry], check=True)
        entry.write_text("working version")
        (shared / "new.asm").write_text("uncommitted source")
        (shared / ".gitignore").write_text(".cache/\n")
        for root in (self.project / ".workspace", shared / ".cache"):
            root.mkdir()
            (root / "link").symlink_to(shared)
        (self.project / "unrelated").write_text("not an input")
        description = self.text.replace("code_folder=source", "code_folder=../code")
        description = description.replace("[build]", f"[build]\ngit_repository={shared}\n"
                                                     f"asm_entry_point={entry}")
        (self.project / "project.yaze").write_text(description)
        self.prepare()
        _, draft = workbench.load_packet(self.out)
        config = workbench.descriptor(draft / "project.yaze")
        private = workbench.within(draft, config["files"]["code_folder"])
        self.assertEqual(workbench.within(draft, config["build"]["git_repository"]), private)
        private_entry = workbench.within(draft, config["build"]["asm_entry_point"])
        self.assertEqual(private_entry.read_text(), "working version")
        self.assertTrue((private / "new.asm").is_file())
        private_entry.write_text("edited draft")
        self.assertEqual(entry.read_text(), "working version")
        for path in (draft / "unrelated", draft / ".workspace", private / ".cache", private / ".git"):
            self.assertFalse(path.exists())

    def test_external_asm_entry_outside_declared_source_is_rejected(self):
        (self.project / "project.yaze").write_text(
            self.text.replace("[build]", "[build]\nasm_entry_point=../elsewhere.asm"))
        with self.assertRaisesRegex(ValueError, "escapes"):
            self.prepare()
        self.assertFalse(self.out.exists())

    def test_receipt_and_stale_build_preserved_outside_draft(self):
        self.prepare()
        self.assertFalse((self.out / "Draft.yazeproj/project.yaze.native-save.json").exists())
        self.assertEqual((self.out / "inherited-history/project.yaze.native-save.json").read_text(),
                         '{"old":true}')
        self.assertEqual((self.out / "inherited-history/built.sfc").read_bytes(), b"stale build")

    def test_draft_manifest_binds_copied_rom_and_preserves_inherited_receipt(self):
        inherited = '{"version":2,"romChecksum":"stale","rom_sha1":"old",' \
                    '"editorProducer":{"cliSourceCommit":"historical"},' \
                    '"user_metadata":{"note":"keep this"}}\n'
        (self.project / "manifest.json").write_text(inherited)
        before = workbench.inventory(self.project)
        self.prepare()
        draft = self.out / "Draft.yazeproj"
        manifest = json.loads((draft / "manifest.json").read_text())
        checksum = hashlib.sha1((draft / "rom").read_bytes()).hexdigest()
        self.assertEqual(manifest["romChecksum"], checksum)
        self.assertEqual(manifest["rom_sha1"], checksum)
        self.assertNotIn("editorProducer", manifest)
        self.assertEqual(manifest["user_metadata"], {"note": "keep this"})
        self.assertIn("shore-04 draft", manifest["name"])
        self.assertEqual((self.out / "inherited-history/manifest.json").read_text(),
                         inherited)
        self.assertEqual(workbench.inventory(self.project), before)
        self.assertEqual(workbench.feedback(self.out)["changed_files"], [])

    def test_draft_without_manifest_gets_current_checksum_without_save_claim(self):
        self.prepare()
        draft = self.out / "Draft.yazeproj"
        manifest = json.loads((draft / "manifest.json").read_text())
        self.assertEqual(manifest["romChecksum"],
                         hashlib.sha1((draft / "rom").read_bytes()).hexdigest())
        self.assertNotIn("editorProducer", manifest)
        self.assertFalse((draft / "project.yaze.native-save.json").exists())

    def test_preserves_labels_and_relocates_only_known_fields(self):
        self.prepare()
        text = (self.out / "Draft.yazeproj/project.yaze").read_text()
        self.assertIn("# preserve comments\n", text)
        self.assertIn("37=Water control", text)
        self.assertIn(f"build_target={self.out}/Draft.yazeproj/built.sfc", text)
        self.assertNotIn("/shared/", text)

    def test_reference_pixels_are_not_imported(self):
        ref = self.root / "temple.png"
        ref.write_bytes(b"unbound illustration")
        packet = workbench.prepare(self.project, self.out, "overworld", 0x90,
                                   "temple", references=[ref])
        self.assertEqual(packet["references"][0]["state"], "unbound-reference-only")
        self.assertEqual(workbench.feedback(self.out)["changed_files"], [])
        self.assertEqual((self.out / "baseline.rom").read_bytes(),
                         (self.out / "Draft.yazeproj/rom").read_bytes())

    def test_modified_baseline_refused(self):
        self.prepare()
        (self.out / "baseline.rom").write_bytes(b"changed")
        with self.assertRaisesRegex(ValueError, "baseline changed"):
            workbench.feedback(self.out)

    def test_modified_source_baseline_refused(self):
        self.prepare()
        (self.out / "baseline-files/source/sky.bin").write_bytes(b"changed")
        with self.assertRaisesRegex(ValueError, "source baseline changed"):
            workbench.feedback(self.out)

    def test_id_cannot_inject_project_fields(self):
        with self.assertRaisesRegex(ValueError, "Proposal ID"):
            workbench.prepare(self.project, self.out, "overworld", 0x90,
                              "draft\n[files]\nrom_filename=/Main.sfc")
        self.assertFalse(self.out.exists())

    def test_modified_draft_path_cannot_escape(self):
        self.prepare()
        path = self.out / "proposal.json"
        data = json.loads(path.read_text())
        data["draft_project"] = "../../Original.yazeproj"
        path.write_text(json.dumps(data))
        with self.assertRaisesRegex(ValueError, "escapes"):
            workbench.feedback(self.out)

    def test_output_inside_source_refused(self):
        self.out = self.project / "proposal"
        with self.assertRaisesRegex(ValueError, "outside"):
            self.prepare()

    def test_existing_output_is_preserved(self):
        self.out.mkdir()
        (self.out / "user-note").write_text("keep")
        with self.assertRaisesRegex(ValueError, "new directory"):
            self.prepare()
        self.assertEqual((self.out / "user-note").read_text(), "keep")

    def test_byte_spans_account_for_append_truncate_and_unchanged(self):
        self.assertEqual(workbench.byte_spans(b"abc", b"abc"), [])
        self.assertEqual(workbench.byte_spans(b"abc", b"ab"), [{"offset": 2, "length": 1}])
        self.assertEqual(workbench.byte_spans(b"a", b"abc"), [{"offset": 1, "length": 2}])

    def test_feedback_identical_rom_skips_comparison_but_checks_sources(self):
        self.prepare()
        (self.out / "Draft.yazeproj/source/sky.bin").write_bytes(b"new image")
        with mock.patch.object(workbench, "stream_byte_spans") as spans, \
                mock.patch.object(workbench, "z3ed_json") as compare:
            report = workbench.feedback(self.out)
        spans.assert_not_called()
        compare.assert_not_called()
        self.assertEqual(report["rom_changed_spans"], [])
        self.assertEqual([c["path"] for c in report["changed_files"]], ["source/sky.bin"])

    def test_feedback_preserves_case_only_rom_rename(self):
        self.prepare()
        draft = self.out / "Draft.yazeproj"
        (draft / "rom").rename(draft / "ROM")
        if not (draft / "rom").exists():
            self.skipTest("Descriptor no longer resolves on case-sensitive filesystems")
        report = workbench.feedback(self.out)
        self.assertEqual(report["semantic_diff"]["status"], "rom_unchanged")
        self.assertEqual([c["path"] for c in report["changed_files"]], ["ROM", "rom"])
        (draft / "ROM").write_bytes(bytes(range(255)))
        with mock.patch.object(workbench, "z3ed_json",
                               return_value={"mode": "area", "maps": []}):
            report = workbench.feedback(self.out)
        self.assertEqual(report["rom_changed_spans"], [{"offset": 255, "length": 1}])
        self.assertEqual(report["semantic_diff"]["status"], "compared")

    def test_feedback_rejects_uninventoried_rom_with_same_bytes_as_an_asset(self):
        self.prepare()
        draft = self.out / "Draft.yazeproj"
        (draft / "copy").write_bytes((draft / "rom").read_bytes())
        after = workbench.inventory(draft)
        del after["rom"]
        with mock.patch.object(workbench, "inventory", return_value=after):
            with self.assertRaisesRegex(ValueError, "ROM changed during feedback"):
                workbench.feedback(self.out)

    def test_feedback_rejects_changed_rom_during_comparison(self):
        self.prepare()
        edited = self.out / "Draft.yazeproj/rom"
        edited.write_bytes(b"first save")

        def concurrent_save(*args):
            edited.write_bytes(b"second save")
            return {"maps": [], "mode": "area"}

        with mock.patch.object(workbench, "z3ed_json", side_effect=concurrent_save):
            with self.assertRaisesRegex(ValueError, "ROM changed during feedback"):
                workbench.feedback(self.out)

    def test_feedback_missing_or_symlinked_baseline_refused(self):
        self.prepare()
        captured = self.out / "baseline-files/source"
        captured.rename(self.out / "stored")
        with self.assertRaisesRegex(ValueError, "source baseline changed"):
            workbench.feedback(self.out)
        captured.symlink_to(self.out / "stored", target_is_directory=True)
        with self.assertRaisesRegex(ValueError, "Symlink"):
            workbench.feedback(self.out)

    def test_baseline_inventory_cannot_reference_an_external_file(self):
        self.prepare()
        manifest = self.out / "baseline-files.json"
        entries = json.loads(manifest.read_text())
        entries["../../Original.yazeproj/source/sky.bin"] = entries["source/sky.bin"]
        manifest.write_text(json.dumps(entries))
        packet = self.out / "proposal.json"
        data = json.loads(packet.read_text())
        data["baseline_files_inventory_sha256"] = workbench.digest(manifest)
        packet.write_text(json.dumps(data))
        with self.assertRaisesRegex(ValueError, "source baseline changed"):
            workbench.feedback(self.out)

    def test_sparse_changes_skip_equal_pages_and_coalesce_at_boundaries(self):
        page = 16384
        original = bytes(page * 6)
        edited = bytearray(original)
        edited[page - 1:page + 1] = b"xy"
        edited[2 * page - 1] = 1
        edited[4 * page:] = b"x" * (2 * page + 7)
        expected = [{"offset": page - 1, "length": 2},
                    {"offset": 2 * page - 1, "length": 1},
                    {"offset": 4 * page, "length": 2 * page + 7}]
        for left, right in ((original, edited), (edited, original)):
            with mock.patch.object(workbench, "zip_longest",
                                   wraps=workbench.zip_longest) as scan:
                result = workbench.stream_byte_spans(io.BytesIO(left), io.BytesIO(right))
            self.assertEqual(result, expected)
            self.assertEqual(scan.call_count, 5)  # two full pages skipped

    def test_prepare_sanitizes_external_and_equal_hack_manifest_pipeline_paths(self):
        manifest_file = self.project / "source/hack_manifest.json"
        manifest_file.write_text(json.dumps({
            "manifest_version": 2,
            "hack_name": "Zora Test",
            "build_pipeline": {
                "dev_rom": str(self.project / "rom"),
                "patched_rom": str(self.project / "rom"),
            },
        }))
        (self.project / "project.yaze").write_text(
            self.text.replace(
                "code_folder=source\n",
                "code_folder=source\nhack_manifest_file=source/hack_manifest.json\n",
            ))
        self.prepare()
        _, draft = workbench.load_packet(self.out)
        sanitized = json.loads((draft / "source/hack_manifest.json").read_text())
        self.assertEqual(sanitized["build_pipeline"]["dev_rom"], "rom")
        self.assertNotEqual(sanitized["build_pipeline"]["patched_rom"], "rom")
        self.assertFalse(Path(sanitized["build_pipeline"]["patched_rom"]).is_absolute())


if __name__ == "__main__":
    unittest.main()
