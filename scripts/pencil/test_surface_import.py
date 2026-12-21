"""Offline controls for the tablet transfer formats. No project files needed."""

import unittest
from pathlib import Path
from tempfile import TemporaryDirectory
import hashlib
from unittest.mock import patch

import tablet_surface_import as importer


class SurfaceImport(unittest.TestCase):
    def test_desktop_shared_layout_needs_exact_aliases_and_source(self):
        with TemporaryDirectory() as directory:
            root = Path(directory)
            (root / "rom").write_bytes(b"original")
            base = (
                b"role=dev\nrom_filename=rom\nexpected_hash="
                + hashlib.sha1(b"original").hexdigest().encode()
                + b"\nminish_terrain=M1keep\noverlay_terrain=B14002"
                + b"123" * 1024
                + b"456" * 1024
                + b"\n"
            )
            (root / "project.yaze").write_bytes(base)
            with patch.object(importer, "decode") as read, patch.object(
                importer, "overlays", return_value=b"result"
            ) as write:
                for group, tile in [([145], 0x123), ([145, 158], 0x124)]:
                    read.return_value = [(group, [tile] * 1024)]
                    with self.assertRaises(ValueError):
                        importer.desktop(root, None)
                write.assert_not_called()
                read.return_value = [([145, 158], [0x123] * 1024)]
                project, image = importer.desktop(root, None)
                write.assert_called_once_with(
                    b"original", None, {(145, 158): [0x456] * 1024}
                )
                self.assertIn(b"minish_terrain=M1keep", project)
                self.assertNotIn(b"overlay_terrain", project)
                self.assertEqual(image, b"result")
                self.assertEqual((root / "project.yaze").read_bytes(), base)

    def test_minish_slot_and_existing_records(self):
        source = b"[project]\nname=example\n"
        one = importer.minish(source, {207: [42] * 1024})
        two = importer.minish(one, {192: [0] * 1024})
        payload = two.splitlines()[1].split(b"=")[1]
        self.assertEqual(len(payload), 2 + 2 * 3096)
        self.assertEqual(payload[:4], b"M100")
        self.assertEqual(payload[-3096:-3094], b"F0")
        self.assertEqual(payload[-3:], b"02A")
        with self.assertRaises(ValueError):
            importer.minish(one, {207: [0] * 1024})
        with self.assertRaises(ValueError):
            importer.minish(one.replace(b"M1", b"M2"), {193: [0] * 1024})

    def test_nibble_neighbors(self):
        class Decoder:
            MAP32_EXPANDED_PCS = (0, 6, 12, 18)

        data = bytearray(24)
        importer.write_blank(data, Decoder, 0, [0xABC] * 4)
        importer.write_blank(data, Decoder, 1, [0x123] * 4)
        self.assertEqual(data, bytes.fromhex("bc230000a100") * 4)

    def test_256_byte_run(self):
        self.assertEqual(importer.compress(bytes(256)), bytes.fromhex("e4ff00ff"))

    def test_shared_sources_fingerprint(self):
        with patch.object(importer, "decode", return_value=[([145, 158], [0] * 1024)]):
            result = importer.fingerprints(None, None)
            self.assertEqual(set(result), {"91", "9E"})
            self.assertEqual(result["91"], result["9E"])


if __name__ == "__main__":
    unittest.main()
