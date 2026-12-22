"""Read-only palette bindings and isolated, native-preflighted Mac reviews."""
import hashlib
import json
from pathlib import Path
import re
import subprocess
import tempfile


def encode(value):
    return json.dumps(value, sort_keys=True, separators=(",", ":")).encode()


def sha(data):
    return hashlib.sha256(data).hexdigest()


def require(ok):
    if not ok:
        raise ValueError("Palette source unavailable or changed")


def word(value):
    require(type(value) is int and 0 <= value <= 32767)
    return value


def reference(version, target, rows, uses, **extra):
    for row in rows:
        require(type(row["id"]) is int and 0 <= row["id"] < 16 and
                len(row["colors"]) == len(row["addresses"]) == 16)
        for color in row["colors"]:
            word(color)
    require(rows and len({r["id"] for r in rows}) == len(rows))
    record = dict(version=version, target=target, rows=rows, uses=uses, **extra)
    return dict(record, fingerprint=sha(encode(record)))


def dungeon(version, key, room, bank=None):
    """Rows 2...7 each omit zero in the native six-by-fifteen table."""
    art = room["art"]
    groups = {}
    for page in art["pages"]:
        require(groups.setdefault(page["row"], page["colors"]) == page["colors"])
    verified = False
    affected = []
    if bank:
        colors = bank["colors"]
        affected = [int(n, 16) for n in bank["affected_rooms"]]
        require(len(colors) == 90 and [c["index"] for c in colors] == list(range(90)))
        require(len(affected) == bank["affected_room_count"] and key["id"] in affected)
        require(bank["scope"] == "shared_global_dungeon_palette" and
                int(bank["room_id"], 16) == key["id"] and
                int(bank["palette_set_id"], 16) == room["palette"] and
                bank["resolved_palette_index"] == art["palette"])
        verified = not art.get("paletteOverride", False)
    rows = []
    for row, values in sorted(groups.items()):
        addresses = [""] * 16
        if verified and 2 <= row <= 7:
            start = (row-2)*15
            if [int(c["snes_color"], 16) for c in colors[start:start+15]] == values[1:]:
                for ink in range(1, 16):
                    addresses[ink] = f"dungeon_main/{art['palette']}/{start+ink-1}"
        rows.append(dict(id=row, colors=values, addresses=addresses))
    target = dict(kind="dungeon", key=f"room-{key['id']}-{key['variant']}",
                  page=key["id"], source=art["palette"], world="Dungeon",
                  background=False, weather=False, source_sha256=sha(encode(bank or groups)),
                  detail=f"Entrance {key['variant']} · header {room['palette']}")
    return reference(version, target, rows, [f"Room ${n:03X}" for n in affected],
                     header=room["palette"], variant=key["variant"],
                     indices=sha(encode([art["sheets"], art["assembly"]])))


def playable(version, area, doc):
    require(0 <= area < 192 and int(doc["map"], 16) == area)
    payload = doc["palette_rows"]
    require(len(payload) == 8 and [r["id"] for r in payload] == list(range(8)))
    target = dict(kind="playable", key=f"playable-{area}", page=area,
                  source=area, world=doc["world"], background=False, weather=False,
                  source_sha256=sha(encode(payload)),
                  detail=f"Parent {doc['parent_area']} · area {doc['area_palette']} · main {doc['main_palette']}")
    return reference(version, target, payload, [])


def bound(version, key, entries):
    """Only a paired Mac export can supply project-specific target bindings."""
    matches = [e for e in entries if e["target"]["key"] == key and e["version"] == version]
    require(len(matches) == 1)
    data = matches[0]
    t = data["target"]
    kind, host, src = t["kind"], t["page"], t["source"]
    require(type(host) is int and type(src) is int and t["world"] and t["detail"] and
            re.fullmatch("[0-9a-f]{64}", t["source_sha256"]) and
            type(t["background"]) is bool and type(t["weather"]) is bool)
    if kind in ("minish", "legacy", "relocated"):
        suffix = "weather" if t["weather"] else "normal"
        suffix += "-background" if t["background"] else ""
        require(key == f"{kind}-{host}-{src}-{suffix}")
        if kind == "minish":
            require(192 <= host == src <= 207 and suffix == "normal")
        else:
            require(0 <= host < 192 and src >= 0)
    else:
        require(kind in ("sprite", "oracle") and key.startswith(kind + "-"))
    return reference(version, t, data["rows"], data["uses"])


def checked_proposal(ref, change):
    require(set(change) == {"fingerprint", "sourceHash", "row", "ink", "before", "after"})
    require(change["fingerprint"] == ref["fingerprint"] and
            change["sourceHash"] == ref["target"]["source_sha256"])
    row, ink, new = change["row"], change["ink"], word(change["after"])
    require(type(row) is int and type(ink) is int and 1 <= ink <= 15)
    selected = next((r for r in ref["rows"] if r["id"] == row), None)
    require(selected and selected["colors"][ink] == word(change["before"]) != new)
    require(ref["target"]["kind"] == "dungeon" and 2 <= row <= 7)
    offset = (row-2)*15 + ink-1
    require(selected["addresses"][ink] == f"dungeon_main/{ref['target']['source']}/{offset}")
    return offset


def review(home, ref, change, inspect):
    index = checked_proposal(ref, change)
    target = ref["target"]
    result = inspect("dungeon-set-palette-color", f"--room=0x{target['page']:X}",
                     f"--index={index}", f"--expect-palette-set=0x{ref['header']:X}",
                     f"--expect-palette-index={target['source']}",
                     f"--expect-color=0x{change['before']:04X}", f"--color=0x{change['after']:04X}",
                     "--manifest=source-native/Roms/hack_manifest.json")
    report = result.get("Set Dungeon Palette Color", result)
    require(report["mode"] == report["status"] == "dry-run" and
            report["preflight_status"] == "success" and report["color_index"] == index and
            int(report["room_id"], 16) == target["page"] and
            report["resolved_palette_index"] == target["source"] and
            int(report["palette_set_id"], 16) == ref["header"] and
            report["scope"] == "shared_global_dungeon_palette" and
            report["manifest_write_policy"] == "block" and
            [f"Room ${int(n, 16):03X}" for n in report["affected_rooms"]] == ref["uses"] and
            int(report["old_color"], 16) == change["before"] and
            int(report["new_color"], 16) == change["after"])
    after = [dict(r, colors=list(r["colors"])) for r in ref["rows"]]
    for r in after:
        if r["id"] == change["row"]:
            r["colors"][change["ink"]] = change["after"]
    record = dict(schema="yaze.ipad.palette_review.v1", source=ref, change=change,
                  rows=after, preflight=report, mode="review_only")
    payload = encode(record)
    folder = home / "sync" / "palette"
    folder.mkdir(parents=True, exist_ok=True)
    dest = folder / (sha(payload) + ".json")
    if not dest.exists():
        with tempfile.TemporaryDirectory(dir=folder) as tmp:
            path = Path(tmp) / "review.json"
            path.write_bytes(payload)
            require(json.loads(path.read_bytes()) == record)
            path.rename(dest)
    require(dest.read_bytes() == payload)
    return dict(staged=1, outcome="review", receipt=sha(payload))


def route(sync, home, root, project, rom, config, version, area, request):
    try:
        query = request["query"]
        kind, page = query["kind"], query["page"]
        change = request.get("change")
        require(type(page) is int and (change is None or kind == "dungeon"))
        with tempfile.TemporaryDirectory(dir=home) as tmp:
            src = sync.prepare_native(tmp, home, root, rom, config)

            def inspect(*args):
                return sync.run_native(tmp, src, *args)

            if kind == "playable":
                require(0 <= page < 192)
                doc = inspect("overworld-tile16-catalog", f"--map=0x{page:X}", "--limit=1")
                ref = playable(version, page, doc)
            elif kind == "dungeon":
                variant = query["variant"]
                require(query["version"] == version and 0 <= page < 336 and
                        type(variant) is int and -1 <= variant <= 255)
                room = sync.library_preview(inspect, Path(tmp), "room", page, variant)
                try:
                    raw = inspect("dungeon-get-palette", f"--room=0x{page:X}")
                    bank = raw.get("Dungeon Palette", raw)
                    ref = dungeon(version, dict(id=page, variant=variant), room, bank)
                except (ValueError, KeyError, subprocess.CalledProcessError):
                    # A project override may resolve a different palette. Retain
                    # display rows but remove all shared backing permissions.
                    ref = dungeon(version, dict(id=page, variant=variant), room)
            else:
                require(kind == "bound")
                ref = bound(version, query["key"], json.loads((home / "art/palette-references.json").read_bytes()))
                require(query["version"] == version and
                        query["sourceHash"] == ref["target"]["source_sha256"])

            def unchanged():
                require(src.read_bytes() == rom and (root / "rom").read_bytes() == rom and
                        (root / "project.yaze").read_bytes() == project)

            unchanged()
            if change is None:
                return dict(area=area, staged=0, reference=ref)

            def preflight(*args):
                result = inspect(*args)
                unchanged()
                return result

            return dict(area=area, **review(home, ref, change, preflight))
    except (KeyError, TypeError, ValueError, OSError, subprocess.SubprocessError) as error:
        raise sync.Conflict() from error
