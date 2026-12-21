"""Read-only room projection. Never interpret a graphics donor as an entrance."""
import subprocess


def camera_row(row):
    if row["is_spawn_point"] is not False:
        raise ValueError("regular entrance required")
    p, c, props = row["position"], row["camera"], row["properties"]
    return dict(room=int(row["room_id"], 16), entrance=int(row["entrance_id"], 16),
                playerX=p["x"], playerY=p["y"], x=c["x"], y=c["y"],
                triggerX=c["trigger_x"], triggerY=c["trigger_y"],
                scrolling=int(props["scrolling"], 16), quadrant=int(props["scroll_quadrant"], 16),
                bounds=[int(row["camera_boundaries"][key], 16)
                        for key in "qn fn qs fs qw fw qe fe".split()])


def project(info, variant, collision, network=None, entrance=None, adjacent=(), starts=None):
    room = info["room_id"]
    if not 0 <= room < 336:
        raise ValueError("invalid room")
    camera = camera_row(entrance) if entrance else None
    if camera and (camera["room"], camera["entrance"]) != (room, variant):
        camera = None
    actors = []
    for index, actor in enumerate(info["sprites"]):
        x, y = actor["x"], actor["y"]
        if not (0 <= x < 32 and 0 <= y < 32 and actor.get("coordinate_space", "room_tile16") == "room_tile16"):
            raise ValueError("unknown actor coordinates")
        actors.append(dict(index=actor.get("index", index), sprite=int(actor["sprite_id"], 16),
                           subtype=actor["subtype"], layer=actor["layer"], cell=y*128+x*2))
    authored = {}
    if collision is not None:
        if collision["room_id"] != room or collision["status"] != "success":
            raise ValueError("collision source mismatch")
        for cell in collision["tiles"]:
            if cell["override_present"]:
                x, y = cell["x"], cell["y"]
                if not (0 <= x < 64 and 0 <= y < 64) or y*64+x in authored:
                    raise ValueError("invalid collision cell")
                authored[y*64+x] = int(cell["tile"], 16)
    native = None
    if network:
        matches = [row for row in network["rooms"] if int(row["room_id"], 16) == room]
        if len(matches) != 1:
            raise ValueError("incorrect network projection")
        native = matches[0].get("tablet")
    pipe = room == 0xA6
    linked = any(a["sprite"] in (0xA3, 0xAF, 0xB0) for a in actors)
    is_rail = lambda v: 0xB0 <= v <= 0xBE or 0xD0 <= v <= 0xD3
    packets = []
    for layer in range(2 if native and not pipe else 1):
        custom = authored if not layer else {}
        blocked, joins, tiles = [], [], dict(custom)
        if native and not pipe:
            tiles = {r["cell"]: r["tile"] for r in native["rails"] if r["layer"] == layer}
            if not layer:
                blocked = list(map(int, native["blocked"]))
                joins = native["joins"]
        blocked += [i for i, v in custom.items() if v and not is_rail(v)]
        kind = "pipeA6" if pipe else "cart"
        if not pipe and not (any(map(is_rail, tiles.values())) or
                              (linked and any(a["layer"] == layer and a["sprite"] in (0xA3, 0xAF, 0xB0)
                                              for a in actors))):
            if layer or not camera:
                continue
            kind = "camera"
        packets.append(dict(room=room, entrance=variant, layer=layer, kind=kind,
                            resolved=bool(native and collision and not pipe and not layer),
                            starts=starts if kind == "cart" else None, joins=joins, blocked=sorted(set(blocked)),
                            adjacent=[camera_row(row) for row in adjacent] if camera else [],
                            actors=actors, tiles=tiles, authored=custom, camera=camera if layer == 0 else None))
    return packets


def room_routes(inspect, info, variant, *, audited=None, transitions=()):
    """Optional native commands never prevent opening a legacy room."""
    def optional(*args):
        try:
            return inspect(*args)
        except (subprocess.SubprocessError, OSError, ValueError):
            return {}
    room = info["room_id"]
    arg = f"--room=0x{room:X}"
    entrance = optional("dungeon-get-entrance", f"--entrance=0x{variant:X}") if variant >= 0 else None
    collision = optional("dungeon-list-custom-collision", arg).get("Dungeon Custom Collision")
    network = None
    if room != 0xA6:
        neighbors = [n for n in (room, room-16, room+16, room-1, room+1)
                     if 0 <= n < (296 if room < 296 else 336) and abs(n%16-room%16) <= 1]
        network = optional("dungeon-minecart-route", "--rooms=" + ",".join(hex(n) for n in neighbors),
                           "--tablet-rails").get("Minecart Route Network")
    try:
        starts = validated_starts(*audited) if audited else None
        adjacent = []
        for target_room, target_entrance in transitions:
            if abs(target_room%16-room%16) + abs(target_room//16-room//16) != 1:
                continue
            next_row = optional("dungeon-get-entrance", f"--entrance=0x{target_entrance:X}")
            if (next_row and int(next_row["room_id"],16) == target_room
                    and int(next_row["entrance_id"],16) == target_entrance):
                adjacent.append(next_row)
        return project(info, variant, collision, network, entrance, adjacent, starts)
    except (ValueError, TypeError, KeyError):
        return []


def validated_starts(report, rom_digest, symbol_digest):
    """Consume an owner-supplied full validate_minecart_starts report, never source guesses."""
    if (not all(isinstance(h, str) and len(h) == 64 and
                all(c in "0123456789abcdef" for c in h) for h in (rom_digest, symbol_digest))
            or report.get("rom_sha256") != rom_digest or report.get("symbols_sha256") != symbol_digest
            or report.get("status") != "pass" or report.get("issue_count") != 0
            or report.get("compiled_track_count") != 32
            or sorted(row["track"] for row in report["tracks"]) != list(range(32))):
        raise ValueError("no matching complete compiled start audit")
    starts = []
    for row in report["tracks"]:
        start = row["start"]
        if row["status"] == "disabled" and start["room"] == 0:
            continue
        if (row["status"] != "pass" or row["initial_match_count"] != 1 or
                not 0 < start["room"] < 336 or start["x"] // 512 != start["room"] % 16
                or start["y"] // 512 != start["room"] // 16 or start["x"] % 8 or start["y"] % 8
                or not row["stop_samples"]
                or any(s["collision"] not in range(0xB7, 0xBB) for s in row["stop_samples"])):
            raise ValueError("invalid home placement")
        starts.append(dict(route=row["track"], room=start["room"], x=start["x"], y=start["y"]))
    return starts
