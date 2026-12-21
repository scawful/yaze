"""Offline source and packet checks. No CLI binary, project or ROM needed."""
import json
import os
from pathlib import Path
import re
import unittest

from room_shapes_doctor import room_shapes_doctor


class ShapeDoctorTests(unittest.TestCase):
    def setUp(self):
        self.row = dict(room_id=335, header_valid=True, objects_valid=True)
        self.diagnostic = dict(id="diagonal_wall_missing_join_wall")
        self.report = dict(scope="single_room", rooms=[json.dumps(self.row)],
                           room_capacity=336, room_layout_version=2,
                           findings=[json.dumps(self.diagnostic)],
                           wall_lint_rules=["diagonal_wall_unmasked_back",
                                            "diagonal_wall_missing_join_wall",
                                            "wall_corner_missing_arm"])

    def inspect(self, *args):
        self.assertEqual(args, ("dungeon-doctor", "--room=0x14F"))
        return self.report

    def test_descriptor(self):
        result = room_shapes_doctor(self.inspect, 335)
        self.assertEqual(result["issues"], [self.diagnostic["id"]])
        for key, value in [("room_layout_version", 1), ("room_capacity", 335),
                           ("scope", "all_rooms"), ("rooms", [dict(self.row, room_id=3)]),
                           ("findings", ["broken"]), ("wall_lint_rules", [])]:
            before = self.report[key]
            self.report[key] = value
            self.assertIsNone(room_shapes_doctor(self.inspect, 335))
            self.report[key] = before
        self.report.update(rooms=[self.row], findings=[])
        self.assertEqual(room_shapes_doctor(self.inspect, 335)["issues"], [])

    def test_native_contract(self):
        # The paired z3ed can be built from a newer native renderer checkout.
        root = Path(os.environ.get("YAZE_PENCIL_RENDERER_SOURCE", Path(__file__).resolve().parents[2]))
        dungeon = root / "src/zelda3/dungeon"
        diagonal = (dungeon / "draw_routines/diagonal_routines.cc").read_text()
        self.assertIn("(ctx.object.size_ & 0x0F) + 6", diagonal)
        self.assertIn("row < 5", diagonal)
        cover = (dungeon / "draw_routines/corner_routines.cc").read_text()
        self.assertIn("(ctx.object.size_ & 0x0F) + 4", cover)
        self.assertIn("y = ctx.object.y_ - row", cover)
        rules = (dungeon / "dungeon_layout_lints.cc").read_text()
        for rule in self.report["wall_lint_rules"]:
            self.assertIn(rule, rules)
        tests = (root / "test/unit/cli/dungeon_edit_commands_test.cc").read_text()
        block = tests.split("FlagsDiagonalWallWithoutAlignedCeilingMask)", 1)[1].split("TEST(", 1)[0]
        donor = block.split("const auto canonical = RunDoctorFindings({", 1)[1]
        rows = re.findall(r"RoomObject\(([^)]+)\)", donor)
        self.assertEqual([tuple(int(v, 0) for v in r.split(",")) for r in rows[:3]],
                         [(13, 2, 10, 1, 0), (160, 2, 4, 2, 0), (97, 2, 11, 6, 0)])


if __name__ == "__main__":
    unittest.main()
