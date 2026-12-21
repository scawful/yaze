"""Project native dungeon inspection results into an optional tablet room field."""


def mechanics(info):
    def number(value):
        return int(value, 16) if isinstance(value, str) else value

    props = info["properties"]
    settings = {key: int(props[key]) for key in (
        "palette", "blockset", "spriteset", "layout", "floor1", "floor2",
        "effect", "tag1", "tag2", "bg2_mode", "collision_mode", "is_dark"
    ) if key in props}
    sprites = info["sprites"]
    flags = None
    if all(row.get("index") == i and row.get("coordinate_space") == "room_tile16"
           and "key_drop" in row for i, row in enumerate(sprites)):
        flags = [dict(subtype=row["subtype"], layer=row["layer"], drop=row["key_drop"])
                 for row in sprites]
    expanded = [dict(index=d["index"], type=number(d["type_id"]),
                     slug=d["expanded_door_slug"], base=number(d.get("base_behavior")),
                     portal=d.get("minecart_portal"), compiled=d.get("compiled_in_rom"))
                for d in info["doors"] if d.get("is_expanded_door")]
    stairs = []
    resolution = info.get("staircase_resolution", {})
    for s in resolution.get("objects", []):
        status = "custom_collision" if resolution.get("custom_collision") else s["status"]
        ready = status == "resolved" and resolution.get("layout_loaded") is True
        stairs.append(dict(x=s["x"], y=s["y"], status=status, slot=s.get("slot"),
                           plane=s.get("arrival_plane"), source=s.get("destination_source"),
                           target=number(s.get("destination_room")) if ready else None))
    return dict(room=info["room_id"], flags=flags, settings=settings, stairs=stairs,
                expanded=expanded, overrides=([int(v) for v in info["collision_overrides"]]
                                               if "collision_overrides" in info else None),
                routes=info.get("room_links"))
