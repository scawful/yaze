"""Project-lock, retry and stale-write checks for paired surface saves."""

import base64
from pathlib import Path
import tempfile
import unittest

from tablet_surface_sync import route, sha


class Conflict(Exception):
    pass


class SurfaceSync(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name).resolve() / "Test.yazeproj"
        self.root.mkdir()
        self.path = self.root / "project.yaze"
        self.original = b"[project]\nname=Test\n"
        self.path.write_bytes(self.original)
        (self.root / "rom").write_bytes(b"test")
        self.version = sha(self.original + b"test")
        self.pack = dict(
            version=self.version,
            anchor="abc",
            minishPreview=base64.b64encode(b"art").decode(),
        )
        self.doc = dict(
            identity=f"abc-{self.version}-Minish-192-{sha(b'art')}",
            host=4,
            aliases=[192],
            tiles=[0] * 1024,
        )

    def send(self, previous=""):
        return route(
            self.root,
            self.path.read_bytes(),
            b"test",
            dict(editor_lock_file="../.rom-editor.lock"),
            4,
            dict(surfaceV1=self.doc, anchor="abc", previous=previous),
            self.pack,
            Conflict,
        )

    def test_locked_then_repeat_then_edit(self):
        lock = self.root.parent / ".rom-editor.lock"
        lock.write_bytes(b"held")
        draft = self.send()
        self.assertEqual(lock.read_bytes(), b"held")
        self.assertEqual(self.path.read_bytes(), self.original)
        self.assertIn("draft", draft["status"])
        lock.unlink()
        self.send()
        self.assertIn(b"minish_terrain=M1", self.path.read_bytes())
        self.doc["tiles"][0] = 42
        with self.assertRaises(Conflict):
            self.send()
        result = self.send(draft["revision"])
        self.assertEqual(result, self.send(draft["revision"]))
        self.assertIn(b"00025B02A", self.path.read_bytes())
        self.assertEqual((self.root / "rom").read_bytes(), b"test")
        self.assertFalse(lock.exists())

    def test_conflicts(self):
        self.doc["tiles"][0] = 4096
        with self.assertRaises(Conflict):
            self.send()
        self.doc["tiles"][0] = 1
        self.doc["aliases"] = [193]
        with self.assertRaises(Conflict):
            self.send()
        self.doc["aliases"] = [192]
        self.path.write_bytes(self.original + b"other=1\n")
        with self.assertRaises(Conflict):
            self.send()


if __name__ == "__main__":
    unittest.main()
