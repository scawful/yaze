"""Evaluate an unsaved dungeon roster with the project's sprite-sheet checker."""
import json
import re
from pathlib import Path
import sys


def display_name(name):
    return re.sub(r"(?<=[a-z])(?=[A-Z])", " ", name.replace("_", " "))


def main():
    request = json.load(sys.stdin)
    root = Path(request["source"])
    sys.path.insert(0, str(root / "Scripts" / "Build"))
    import check_sprite_sheet_compat as checker

    room = request["room"]
    header = request["header"]
    # Same underworld blockset selection as the build checker. Workbench
    # supplies both live table entries so unsaved sheet edits take effect.
    raw_blockset = room == 0xC9 and header == 0x22
    blockset = header if raw_blockset else header + 0x40
    raw = request["raw"] if raw_blockset else request["underworld"]
    if len(raw) != 4:
        raise ValueError(f"Missing sprite blockset ${blockset:02X}")
    sheets = [b + 0x73 if b else 0 for b in raw]
    contracts = checker.parse_runtime_vram_contracts(root)

    def conflicts(actors):
        findings = checker._detect_runtime_vram_collisions(
            [(0, 0, actor) for actor in actors], sheets, "dungeon",
            room, -1, blockset, contracts
        )
        return [{
            "writer": int(row["trigger_sprite"], 16),
            "reader": int(row["victim_sprite_id"], 16),
            "writer_name": display_name(checker.DYNAMIC_VRAM_SPRITES.get(
                int(row["trigger_sprite"], 16), {}).get("name", "")),
            "reader_name": display_name(row["victim_sprite_name"]),
            "slot": row["colliding_slot"],
            "tiles": [int(t, 16) for t in row.get("overlapping_tiles", [])],
        } for row in findings]

    if "rosters" in request:
        # Picker batch: {roster key: actor list} -> {roster key: conflicts}.
        print(json.dumps({key: conflicts(actors)
                          for key, actors in request["rosters"].items()}))
    else:
        print(json.dumps(conflicts(request["actors"])))


if __name__ == "__main__":
    main()
