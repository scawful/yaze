"""Offline controls for the isolated nest compiler."""

import unittest
from unittest.mock import patch
import tablet_minish_build as nest
from tablet_surface_import import minish


class MinishBuild(unittest.TestCase):
    def test_slot_and_look_identity(self):
        project = minish(b"[project]\n", {192: [0xC82] * 1024, 207: [1] * 1024})
        rows = nest.records(project)
        self.assertEqual(set(rows), {0, 15})
        self.assertEqual(rows[0], (0, nest.DEFAULT, [0xC82] * 1024))
        self.assertEqual(rows[15][2], [1] * 1024)

    def test_missing_duplicate_or_truncated(self):
        one = minish(b"[project]\n", {192: [0] * 1024})
        for project in [
            one[:-3],
            one[:-1] + one[-3097:],
            minish(b"[project]\n", {193: [0] * 1024}),
        ]:
            with self.assertRaises(ValueError):
                nest.records(project)

    def test_no_crossing_native_directory(self):
        class Decoder:
            @staticmethod
            def snes_to_pc(pos):
                return pos - nest.START

            @staticmethod
            def decode_map32_table(rom):
                return [(i, i, i, i) for i in range(256)]

        tiles = [0] * 1024
        for k in range(256):
            i = k // 16 * 64 + k % 16 * 2
            for j in (0, 1, 32, 33):
                tiles[i + j] = k
        with patch.object(nest, "unused_quads", return_value=iter(())):
            with self.assertRaisesRegex(ValueError, "stream budget"):
                nest.terrain(bytes(192), {0: (0, nest.DEFAULT, tiles)}, Decoder)


if __name__ == "__main__":
    unittest.main()
