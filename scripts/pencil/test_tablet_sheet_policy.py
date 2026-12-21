import copy
import hashlib
import json
import tempfile
import unittest
from pathlib import Path

from tablet_sheet_policy import annotate, indexed_art, planar_id, WINDOWS


class PolicyTest(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.work = Path(temp.name)
        self.rom = b"fixture"
        self.project = b"hack_manifest_file=manifest.json\nwrite_policy=warn\n"
        (self.work / "manifest.json").write_text('{"manifest_version":3,"graphics_sheet_regions":{"reserved_sheets":[33]}}')
        self.row = dict(gfx=19, hex="0x13", kind="3bpp-lz2", shares_pointer_with=[],
                        stored_bytes=130, all_empty=False, unreferenced=False,
                        sha1=hashlib.sha1(bytes([128])+bytes(1535)).hexdigest()[:12])
        self.report = dict(sheets=[self.row], rom_sha256=hashlib.sha256(self.rom).hexdigest(),
                           rules={"reserved":{"0x21":"reserved by project config"}})
        self.pixels = bytes([1])+bytes(4095)
        self.art = indexed_art({}, self.pixels, "global", 19)

    def check(self, expected, window=None):
        (self.work / "page.yaze").write_bytes(self.project)
        def inspect(*args):
            self.assertEqual(args, ("gfx-sheet-inventory",) + ((f"--world={window}",) if window else ()))
            return self.report
        rev = hashlib.sha256(self.project+self.rom).hexdigest()
        annotate(self.art, inspect, self.work, self.project, self.rom, rev)
        page = self.art["pages"][0]
        self.assertIs(page["reserved"], not expected)
        if expected:
            fingerprint = hashlib.sha256(self.pixels).hexdigest()
            self.assertEqual(page["clearance"], f'{rev}/{page["window"]}/{page["sheet"]}/{fingerprint}')
        else:
            self.assertNotIn("clearance", page)

    def test_trusted_and_reserved(self):
        self.assertEqual(planar_id(self.pixels), self.row["sha1"])
        self.check(True)
        for key, value in (("reserved","owner"), ("flagged","check"), ("reserved_blocks",[0]),
                           ("shares_pointer_with",[4]), ("unreferenced",True), ("all_empty",True),
                           ("sha1","wrong"), ("engine_loaded",True), ("error","truncated")):
            original = self.row.copy()
            self.row[key] = value
            self.check(False)
            self.row.clear()
            self.row.update(original)
        self.report["rules"]["reserved"]["0x13"]="reserved"
        self.check(False)

    def test_ambiguous(self):
        self.report["sheets"].append(copy.deepcopy(self.row))
        self.check(False)
        self.report["sheets"].pop()
        self.art["sheets"].append(dict(self.art["sheets"][0], fingerprint="other"))
        self.art["pages"].append(dict(self.art["pages"][0],backing=1))
        self.check(False)
        self.assertTrue(self.art["pages"][1]["reserved"])

    def test_window_and_project_source(self):
        self.row.update(gfx=224,hex="0xE0")
        for window in list(WINDOWS)[1:]:
            self.art=indexed_art({}, self.pixels, window, 224)
            self.report.update(window_present=True,window_world=window)
            self.check(True, window)
            self.report.update(window_world="global")
            self.check(False, window)
        spec=json.dumps(dict(schema_version=2,sheets=[dict(global_sheet=224,worlds=[4])])).encode()
        (self.work / "spec.json").write_bytes(spec)
        self.project+=b"source_spec=spec.json\nsource_spec_sha1="+hashlib.sha1(spec).hexdigest().encode()+b"\n"
        self.report.update(window_world="minish")
        self.check(False,"minish")
        self.assertEqual(self.art["pages"][0]["owner"],"Project source")
        self.art=indexed_art({},self.pixels,"lw",224)
        self.report.update(window_world="lw")
        self.check(True,"lw")
        (self.work / "spec.json").write_bytes(b"stale")
        self.check(False,"lw")

    def test_kit_owner_and_sprite(self):
        self.project += b"code_folder=compiler-source\ncustom_gfx_manifest=kits.json\n"
        code = self.work / "compiler-source"
        code.mkdir()
        kit = dict(wall_kit=dict(pages=[dict(owner="kit", provider="oosg", global_sheet=224)]))
        (code / "kits.json").write_text(json.dumps(dict(schema_version=2,assets=[kit])))
        self.check(True)
        self.art=indexed_art({}, self.pixels, "dungeon", 224)
        self.report.update(window_present=True,window_world="dungeon")
        self.row.update(gfx=224,hex="0xE0")
        self.check(False, "dungeon")
        self.assertEqual(self.art["pages"][0]["owner"], "Project source")
        self.art=indexed_art({},self.pixels,"global",127)
        self.report.pop("window_world")
        self.row.update(gfx=127,hex="0x7F")
        spec=json.dumps(dict(schema_version=2,sheets=[dict(sprite_sheet=12)])).encode()
        (code / "spec.json").write_bytes(spec)
        self.project+=b"source_spec=spec.json\nsource_spec_sha1="+hashlib.sha1(spec).hexdigest().encode()+b"\n"
        self.check(False)
        self.assertEqual(self.art["pages"][0]["owner"], "Project source")

    def test_stale_or_blocked(self):
        self.report.update(rom_sha256="stale")
        self.check(False)
        self.report.update(rom_sha256=hashlib.sha256(self.rom).hexdigest())
        self.project=self.project.replace(b"warn", b"read_only")
        self.check(False)


if __name__ == "__main__":
    unittest.main()
