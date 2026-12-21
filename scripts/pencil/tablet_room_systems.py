"""Narrow projection of native saved-room inspection. Never ship source paths."""
import subprocess


def room_systems(info, inspect):
    room = info["room_id"]
    result = dict(room=room, oracle=info.get("oracle_systems"),
                  fill=info.get("water_zone"))
    if "special_objects" in info:
        rows = []
        for row in info["special_objects"]:
            if row["coordinate_space"] != "room_tile8":
                raise ValueError("Unexpected special object coordinates")
            rows.append(dict(kind=row["entity_kind"], x=row["x"], y=row["y"],
                             layer=row["layer"], lit=row.get("lit"),
                             reserved=row.get("reserved_bit"),
                             behavior=row.get("behavior_layer"), order=row.get("load_order")))
        result["special"] = rows
    pots = info.get("pot_items")
    if pots and int(pots["room_id"], 16) == room:
        result["pots"] = [dict(x=p["tile_x"], y=p["tile_y"], item=int(p["item_id"], 16),
                               status=p.get("pair_status", "unknown"))
                          for p in pots["items"]]
    if result["oracle"] and room in (0x25, 0x26, 0x36, 0x37):
        try:
            data = inspect("dungeon-room-states", f"--room=0x{room:X}")
        except (subprocess.CalledProcessError, subprocess.TimeoutExpired):
            return result  # State files are optional in a paired snapshot.
        if int(data["room_id"], 16) != room or not data.get("rom_loaded"):
            return result
        result["states"] = [dict(name=s["name"], cells=s["collision_cells"],
                                 matches=s.get("objects_match_saved"),
                                 generated=s.get("build_generated", False))
                            for s in data["states"] if s.get("decodes") is True]
    return result
