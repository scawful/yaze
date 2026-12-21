"""Join the native dungeon object stream to traced Tile8 writes, never actor slots."""
import base64
import hashlib
import json
from pathlib import Path
import subprocess
import tempfile


def require(condition):
    if not condition:
        raise ValueError("Unresolved dungeon object descriptor")


def digest(value):
    return hashlib.sha256(json.dumps(value, sort_keys=True, separators=(",", ":")).encode()).hexdigest()


def catalog(info, expanded):
    entries = []
    for obj in info["objects"]:
        if obj.get("coordinate_space") != "room_tile8":
            continue
        require(obj["stream_index"] == len(entries) and type(obj["is_expanded"]) is bool)
        item = dict(index=len(entries), object=int(obj["object_id"], 16),
                    name=obj["name"], x=obj["x"], y=obj["y"], size=obj["size"],
                    origin=obj["name_source"], expanded=obj["is_expanded"])
        if obj["is_expanded"]:
            item.update(number=int(obj["expanded_id"], 16), slug=obj["expanded_slug"],
                        param=obj["param"], flags=obj["expanded_flags"],
                        compiled=obj.get("compiled_in_rom"))
        entries.append(item)
    definitions = [dict(number=int(obj["id"], 16), slug=obj["slug"], name=obj["display_name"],
                        compiled=obj["compiled_in_rom"], kind=obj["draw_kind"],
                        category=obj["category"], tags=obj["tags"],
                        options=[p["label"] or p["name"] for p in obj["params"]])
                   for obj in expanded.get("objects", [])]
    require(len({d["number"] for d in definitions}) == len(definitions))
    return dict(entries=entries, definitions=definitions)


def frame(art, index, number):
    # Keep the same last-write and BG mapping as TabletPainting.
    cells = {}
    for cell in art["assembly"][index]:
        require(cell["layer"] in (0, 1, 2) and 0 <= cell["x"] < 64 and 0 <= cell["y"] < 64)
        cells[(cell["layer"] == 1, cell["y"], cell["x"])] = cell
    require(cells)
    words = base64.b64decode(art.get("finalWords") or "", validate=True)
    require(len(words) in (0, 16384))
    covered = {(c["layer"] == 1, c["y"], c["x"])
               for later in art["assembly"][index+1:] for c in later}
    bindings, colors, tiles, priorities = [], {}, [], []
    checked = set()
    for p in art["pages"]:
        require(0 <= p["row"] < 8 and len(p["colors"]) == 16 and
                all(type(w) is int and 0 <= w < 32768 for w in p["colors"]))
        require(colors.setdefault(str(p["row"]), p["colors"]) == p["colors"])
    for (lower, y, x), cell in sorted(cells.items()):
        require(0 <= cell["page"] < len(art["pages"]))
        page = art["pages"][cell["page"]]
        require(0 <= page["backing"] < len(art["sheets"]))
        sheet = art["sheets"][page["backing"]]
        if page["backing"] not in checked:
            pixels = base64.b64decode(sheet["indices"], validate=True)
            require(len(pixels) == 4096 and sheet["limit"] in (3, 7, 15) and
                    max(pixels) <= sheet["limit"] and
                    hashlib.sha256(pixels).hexdigest() == sheet["fingerprint"])
            checked.add(page["backing"])
        slot, tile, row = page["slot"], cell["tile"], page["row"]
        require(0 <= slot < 8 and 0 <= tile < 64 and 0 <= row < 8)
        dma = page.get("frame") is not None
        if dma:
            require(page["frame"] == number and slot in (6, 7) and tile//16 == number)
            char = (432 if slot == 6 else 448) + tile%16
        else:
            char = slot*64+tile
            require(not 432 <= char < 464)
        pos = (y*64+x)*4 + int(lower)*2
        final = int.from_bytes(words[pos:pos+2], "little")
        expected = char | (row << 10) | (cell["flip"] << 14)
        # An occluded write does not inherit priority from the covering tile.
        matched = words and (lower, y, x) not in covered and (final & ~8192) == expected
        priorities.append(bool(final & 8192) if matched else None)
        bindings.append(dict(x=x, y=y, layer=cell["layer"], flip=cell["flip"], row=row,
                             slot=slot, character=char, dma=dma, sheet=page["sheet"],
                             window=page["window"], hash=sheet["fingerprint"],
                             upper=page.get("upper", [])))
        tiles.append(tile)
    return bindings, dict(number=number, merge=art.get("merge"), tiles=tiles, colors=colors, priorities=priorities)


def descriptor(key, entry, renders, metadata=()):
    frames = []
    base = None
    for number, art in enumerate(renders):
        bindings, sample = frame(art, entry["index"], number)
        if base is None:
            base = bindings
        require(base == bindings)
        frames.append(sample)
    require(base and len(frames) == (3 if any(b["dma"] for b in base) else 1))
    result = dict(room=key, entry=entry, bindings=base, frames=frames)
    identity = digest(result)
    matches = [m for m in metadata if m["room"] == key and m["index"] == entry["index"]]
    require(len(matches) <= 1)
    if matches:
        extra = matches[0]
        require(extra["source"] == identity)
        # These are independent annotations. A mask object is not a form gate.
        for field in ("maskObject", "formCondition", "customAsset"):
            if field in extra:
                require(isinstance(extra[field], str) and extra[field].strip())
                result[field] = extra[field]
        if "customFrames" in extra:
            # Authored non-DMA animation may reference only the same proven
            # source pages. The first frame must match the native placement.
            custom = extra["customFrames"]
            require(len(frames) == 1 and result.get("customAsset") and
                    1 < len(custom) <= 64 and custom[0] == frames[0])
            for n, sample in enumerate(custom):
                require(sample["number"] == n and len(sample["tiles"]) == len(base) and
                        len(sample["priorities"]) == len(base) and
                        all(type(i) is int and 0 <= i < 64 for i in sample["tiles"]) and
                        all(p is None or type(p) is bool for p in sample["priorities"]) and
                        sample["colors"].keys() == frames[0]["colors"].keys() and
                        all(len(row) == 16 and all(type(c) is int and 0 <= c < 32768 for c in row)
                            for row in sample["colors"].values()))
            result["frames"] = frames = custom
            result["authored"] = True
        if "sequence" in extra:
            seq = extra["sequence"]
            require(0 < len(seq) <= 256 and all(type(step["frame"]) is int and
                    0 <= step["frame"] < len(frames) and type(step["milliseconds"]) is int and
                    1 <= step["milliseconds"] <= 60000 for step in seq))
            result["sequence"] = seq
    return dict(result, source=identity)


def route(sync, home, root, project, rom, config, version, area, request):
    try:
        key = request["room"]
        ident, variant = key["id"], key["variant"]
        require(key["kind"] == "room" and key["version"] == version and
                type(ident) is int and 0 <= ident < 336 and
                type(variant) is int and -1 <= variant <= 255)
        with tempfile.TemporaryDirectory(dir=home) as tmp:
            source = sync.prepare_native(tmp, home, root, rom, config)

            def read(*args):
                return sync.run_native(tmp, source, *args)

            # Resolve only the two conventional project tables. No filenames,
            # binary paths or asset search roots are accepted from the tablet.
            copies = {}
            for filename in ("object_labels.json", "expanded_objects.json"):
                candidate = root / "compiler-source/Data/dungeons" / filename
                if candidate.is_file():
                    require(candidate.resolve().is_relative_to(root))
                    copy = Path(tmp) / "compiler-source/Data/dungeons" / filename
                    copy.parent.mkdir(exist_ok=True, parents=True)
                    copies[candidate] = candidate.read_bytes()
                    copy.write_bytes(copies[candidate])
            labels = Path(tmp) / "compiler-source/Data/dungeons/object_labels.json"
            objects = labels.with_name("expanded_objects.json")
            options = [f"--object-labels={labels}"] if labels.is_file() else []
            info = read("dungeon-describe-room", f"--room=0x{ident:X}", "--include-objects", *options)
            require(info["room_id"] == ident)
            index = request.get("index")
            if index is None:
                try:
                    args = ["dungeon-list-expanded-objects"]
                    manifest = Path(tmp) / "source-native/Roms/hack_manifest.json"
                    if manifest.is_file():
                        args.append(f"--manifest={manifest}")
                    if objects.is_file():
                        args.append(f"--objects-json={objects}")
                    doc = read(*args)
                    expanded = doc.get("Expanded Objects", doc)
                except subprocess.CalledProcessError:
                    expanded = {}
                result = dict(catalog=catalog(info, expanded), room=key)
            else:
                entries = catalog(info, {})["entries"]
                require(type(index) is int and 0 <= index < len(entries))

                def render(n):
                    def inspect(*args):
                        if args[0] != "dungeon-render":
                            return info if args[0] == "dungeon-describe-room" else read(*args)
                        data = read(*args, f"--animated-frame={n}")
                        require(data["animated_frame"] == n)
                        trace = data["object_art"]["placements"][index]
                        require(trace["cells"])
                        captured[n] = len(trace["cells"])
                        return data
                    room = sync.library_preview(inspect, Path(tmp), "room", ident, variant)
                    require(len(room["art"]["assembly"][index]) == captured[n])
                    return room["art"]

                captured = {}
                first = render(0)
                bindings, _ = frame(first, index, 0)
                renders = [first]
                if any(b["dma"] for b in bindings):
                    renders.extend(render(n) for n in (1, 2))
                path = home / "art/object-variants.json"
                metadata = json.loads(path.read_bytes()) if path.is_file() else []
                result = dict(descriptor=descriptor(key, entries[index], renders, metadata))
            require(all(path.read_bytes() == data for path, data in copies.items()))
            require(source.read_bytes() == rom and (root / "rom").read_bytes() == rom and
                    (root / "project.yaze").read_bytes() == project)
            return dict(result, area=area, staged=0)
    except (KeyError, IndexError, TypeError, ValueError, OSError, subprocess.SubprocessError) as error:
        raise sync.Conflict() from error
