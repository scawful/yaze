"""Optional read-only shape evidence from the matching room inspector."""
import json
import subprocess


def _rows(values):
    # OutputFormatter::AddArrayItem quotes RoomDiagnostic::FormatJson().
    if not isinstance(values, list):
        raise TypeError()
    return [json.loads(row) if isinstance(row, str) else row for row in values]


def room_shapes_doctor(inspect, ident):
    try:
        data = inspect("dungeon-doctor", f"--room=0x{ident:X}")
        version, count = data["room_layout_version"], data["room_capacity"]
        rooms = _rows(data["rooms"])
        required = {"diagonal_wall_unmasked_back", "diagonal_wall_missing_join_wall",
                    "wall_corner_missing_arm"}
        if (data["scope"] != "single_room" or len(rooms) != 1
                or type(version) is not int or type(count) is not int
                or version not in (0, 1, 2) or not 296 <= count <= (296, 320, 336)[version]
                or not 0 <= ident < count or rooms[0]["room_id"] != ident
                or rooms[0]["header_valid"] is not True or rooms[0]["objects_valid"] is not True
                or not required.issubset(data["wall_lint_rules"])):
            return None
        findings = _rows(data["findings"])
        if any(type(f["id"]) is not str for f in findings):
            return None
        return dict(room=ident, capacity=count, layout=version,
                    issues=[f["id"] for f in findings])
    except (KeyError, ValueError, TypeError, OSError, subprocess.SubprocessError):
        return None
