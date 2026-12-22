"""Read saved Oracle terrain into the paired tablet's project. No editor required."""

import base64
import hashlib
import io
import json
import os
import re
from pathlib import Path
import shutil
import subprocess
import tempfile

from PIL import Image
import tablet_sprite_studio


class Conflict(Exception):
    pass


def digest(data):
    return hashlib.sha256(data).hexdigest()


def grid(values):
    if (not isinstance(values, list) or len(values) != 1024
            or any(type(v) is not int or not 0 <= v < 4096 for v in values)):
        raise ValueError("Invalid Tile16 grid")
    return values


def merge(base, local, remote):
    merged = []
    for old, ours, theirs in zip(grid(base), grid(local), grid(remote)):
        if ours != old and theirs not in (old, ours):
            raise Conflict()
        merged.append(theirs if old == ours else ours)
    return merged


def publish(path, data):
    path.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.NamedTemporaryFile(dir=path.parent, delete=False) as f:
        f.write(data)
    os.replace(f.name, path)


def image_data(image):
    buf = io.BytesIO()
    image.save(buf, format="PNG", compress_level=2)
    return buf.getvalue()


def render(sheet, tiles):
    out = Image.new("RGBA", (512, 512))
    for index, tile in enumerate(grid(tiles)):
        x, y = tile % 8 * 16, tile // 8 * 16
        out.paste(sheet.crop((x, y, x + 16, y + 16)), (index % 32 * 16, index // 32 * 16))
    return image_data(out)


ROOM_OBJECTS = "compiler-source/Dungeons/Objects/Data"
ROOM_DATA = "compiler-source/Dungeons/Data/"


def bind_room(settings, project, work):
    # Import only paired object names. Never follow descriptor paths into the host.
    section = ""
    objects = {}
    for raw in project.decode().splitlines():
        line = raw.strip()
        if line.startswith("["):
            section = line
        elif section == "[custom_objects]" and line.startswith("object_"):
            key, _, files = line.partition("=")
            if not re.fullmatch(r"object_0x[0-9a-fA-F]{2}", key) or key in objects:
                raise Conflict()
            for name in files.split(","):
                if (not re.fullmatch(r"[A-Za-z0-9_-]+[.]bin", name)
                        or not (work / ROOM_OBJECTS / name).is_file()):
                    raise Conflict()
            objects[key] = files
    data = work / ROOM_DATA
    if (not objects or not (data / "wall_profiles/wall_profiles.json").is_file()
            or not (work / "compiler-source/Data/graphics/dungeon_bg_sheets.json").is_file()
            or not any((data / "kits").glob("*.kit.json"))
            or settings.count("code_folder=compiler-source") != 1
            or any(line.startswith(("custom_objects_folder=", "enable_custom_objects=",
                                    "[custom_objects]")) for line in settings)):
        raise Conflict()
    for header, value in (("[files]", "custom_objects_folder=" + ROOM_OBJECTS),
                          ("[feature_flags]", "enable_custom_objects=true")):
        if settings.count(header) != 1:
            raise Conflict()
        settings.insert(settings.index(header) + 1, value)
    settings.append("[custom_objects]")
    settings.extend(f"{key}={files}" for key, files in objects.items())


def prepare_native(tmp, home, root, rom, config, room_project=None):
    """Bind every z3ed reader and dry run to the same private preview inputs."""
    work = Path(tmp)
    (work / "base.sfc").write_bytes(rom)
    folders = ["assets/graphics-preview", "compiler-source/Data/graphics",
               "compiler-source/Config", "compiler-source/Util", "source-native/Roms"]
    if room_project is not None:
        if (config.get("code_folder") != "compiler-source"
                or config.get("custom_objects_folder") != ROOM_OBJECTS
                or config.get("enable_custom_objects") != "true"):
            raise Conflict()
        folders.extend(["compiler-source/Core/Generated/dungeon_bg_sheets",
                        ROOM_OBJECTS, ROOM_DATA + "mc_kits", ROOM_DATA + "wall_profiles", ROOM_DATA + "kits"])
        handler = Path(ROOM_OBJECTS).parent / "object_handler.asm"
        if not (root / handler).resolve().is_relative_to(root) or not (root / handler).is_file():
            raise Conflict()
        (work / handler).parent.mkdir(parents=True)
        shutil.copyfile(root / handler, work / handler)
    for sub in folders:
        source = root / sub
        for item in source.rglob("*"):
            if not item.is_file() or item.name.startswith("."):
                continue
            if sub == "source-native/Roms" and item.name != "hack_manifest.json":
                continue
            if not item.resolve().is_relative_to(root):
                raise Conflict()
            dest = work / item.relative_to(root)
            dest.parent.mkdir(exist_ok=True, parents=True)
            shutil.copyfile(item, dest)
    settings = (home / "art/world.yaze").read_text().splitlines()
    if room_project is not None:
        bind_room(settings, room_project, work)
    # Use only the paired, reviewed preview settings, with current input hashes.
    fields = dict(rom_filename=str(work / "base.sfc"),
                  expected_hash=hashlib.sha1(rom).hexdigest(),
                  source_spec_sha1=config["source_spec_sha1"])
    for n, line in enumerate(settings):
        key = line.partition("=")[0]
        if key in fields:
            settings[n] = key + "=" + fields[key]
    (work / "page.yaze").write_text("\n".join(settings) + "\n")
    return work / "base.sfc"


def saved_page(home, root, area, rom, config, decoder):
    # Run z3ed on private inputs. No live paths, build scripts or write commands.
    with tempfile.TemporaryDirectory(dir=home) as tmp:
        work = Path(tmp)
        prepare_native(tmp, home, root, rom, config)
        count, tables = decoder._native_table_addresses(rom)
        if count != 192:
            raise Conflict()
        tiles = grid(sum(decoder.decode_map16_grid(
            rom, area, decoder.decode_map32_table(rom), tables), []))
        subprocess.run(["/usr/bin/nice", "-n", "15", str(Path.home() / ".local/yaze/daily/current/z3ed"),
                        "overworld-tile16-catalog", f"--map=0x{area:02X}", "--scope=all",
                        "--scale=1", "--limit=0", f"--rom={work}/base.sfc",
                        f"--project-context={work}/page.yaze", "--experimental-page-tile16",
                        f"--out-json={work}/tiles.json", f"--out-png={work}/tiles.png",
                        "--format=json"], env={"HOME": tmp, "TMPDIR": tmp, "PATH": os.defpath,
                        "XDG_CONFIG_HOME": tmp}, cwd=work, timeout=40, check=True,
                       stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        info = json.loads((work / "tiles.json").read_bytes())
        if (int(info["map"], 16) != area or len(info["tiles"]) != 4096
                or {int(t["tile16"], 16) for t in info["tiles"]} != set(range(4096))):
            raise Conflict()
        atlas = Image.new("RGBA", (128, 8192))
        sheet = Image.open(work / "tiles.png").convert("RGBA")
        for item in info["tiles"]:
            k = int(item["tile16"], 16)
            x, y = item["cell"]["x"], item["cell"]["y"]
            if not (0 <= x <= sheet.width-16 and 0 <= y <= sheet.height-16):
                raise Conflict()
            atlas.paste(sheet.crop((x, y, x+16, y+16)), (k%8*16, k//8*16))
        return tiles, image_data(atlas)


def world_layout(rom, decoder):
    """Use the same native records as OverworldMap::LoadLayoutProperties."""
    count, tables = decoder._native_table_addresses(rom)
    if count != 192:
        raise Conflict()
    parents = list(rom[tables["parent"]:tables["parent"] + count])
    sizes = rom[tables["area_size"]:tables["area_size"] + count]
    if len(parents) != count or len(sizes) != count:
        raise Conflict()
    for page, parent in enumerate(parents):
        if parent >= count or parents[parent] != parent or sizes[parent] > 3:
            raise Conflict()
        w, h = ((1, 1), (2, 2), (2, 1), (1, 2))[sizes[parent]]
        members = [parent + x + 8*y for y in range(h) for x in range(w)]
        if (parent % 8 + w > 8 or parent % 64 // 8 + h > 8 or page not in members
                or any(parents[m] != parent for m in members)):
            raise Conflict()
    return parents


def area_entities(parents, area, inspect):
    """Keep positions in world pixels until the owning storage page is known."""
    pages = [i for i, p in enumerate(parents) if p == parents[area]]
    pins = []

    def add(owner, kind, code, name, x, y, phase=None, index=None):
        page = owner // 64 * 64 + y // 512 * 8 + x // 512
        if owner not in pages or page not in pages or not (0 <= x < 4096 and 0 <= y < 4096):
            return
        pins.append(dict(kind=kind, code=code, name=name, phase=phase, index=index,
                         page=page, x=x % 512, y=y % 512))

    for group in ("sprites", "items", "warps"):
        records = inspect("overworld-list-" + group)["Overworld " + group.title()][group]
        for row in records:
            owner = int(row["map_id"], 16)
            if owner not in pages or row.get("deleted"):
                continue
            pos = row["pixel_pos" if group == "items" else "position"]
            x, y = map(int, pos.strip("()").split(","))
            if group == "sprites":
                add(owner, "Sprite", int(row["sprite_id"], 16), row["name"], x, y, row["phase"], row["list_index"])
            elif group == "items":
                add(owner, "Item", int(row["item_id"], 16), row["item_name"], x, y)
            elif row["type"] in ("entrance", "hole"):
                add(owner, "Hole" if row["is_hole"] else "Entrance",
                    int(row["entrance_id"], 16), row.get("entrance_name", ""), x, y)
    # ListWarps currently omits exits. Describe each member for its room links.
    for page in pages:
        result = inspect("overworld-describe-map", f"--screen=0x{page:02X}")
        if int(result["screen_id"], 16) != page:
            raise Conflict()
        for row in result["exits"]:
            add(page, "Exit", row["room_id"], "Room", row["x"], row["y"])
    return pins


def label_entities(pins, project):
    # Read only the project label namespaces that describe these records.
    sections = {"[labels_sprite]": "Sprite", "[labels_room]": "Exit",
                "[labels_entrance]": "Entrance"}
    labels = {}
    kind = None
    for raw in project.decode().splitlines():
        line = raw.strip()
        if line.startswith("["):
            kind = sections.get(line)
        elif kind and "=" in line:
            key, value = line.split("=", 1)
            if value.strip():
                labels[kind, key.strip()] = value.strip()[:160]
    for pin in pins:
        code = pin["code"]
        kind = "Entrance" if pin["kind"] == "Hole" else pin["kind"]
        for key in (str(code), f"0x{code:02X}", f"0x{code:03X}", f"0x{code:04X}", f"${code:02X}"):
            if (kind, key) in labels:
                pin["name"] = labels[kind, key]
                break


# Wire keys match z3ed's verified change report. No client-supplied CLI names.
PROPERTY_FIELDS = {
    "area_graphics": ("Area GFX", 255),
    "area_palette": ("Area palette", 255),
    "main_palette": ("Main palette", 255),
    "animated_gfx": ("Animated GFX", 255),
    "subscreen_overlay": ("Subscreen layer", 65535),
    "area_specific_bg_color": ("Background color", 32767),
    "sprite_graphics_p0": ("Sprite GFX", 255),
    "sprite_palette_p0": ("Sprite palette", 255),
}


def property_rows(page, summary, owner):
    rows = [dict(key="owner", label="Edit target", detail=f"Map ${owner:02X}")]

    for key, (label, maximum) in PROPERTY_FIELDS.items():
        if key.endswith("_p0"):
            if page < 128:  # Native writer publishes Special phase 0 only.
                continue
            value = summary["sprite_graphics" if key == "sprite_graphics_p0" else "sprite_palettes"][0]
        else:
            value = summary[key]
        rows.append(dict(key=key, label=label, value=int(value, 16), maximum=maximum))
    for name, field in [("Message", "message_id"), ("Music", "area_music"),
                        ("Static GFX", "static_graphics"), ("Sprite GFX", "sprite_graphics"),
                        ("Sprite palette", "sprite_palettes")]:
        if page >= 128 and field.startswith("sprite_"):
            continue
        values = summary[field]
        text = " ".join(values) if isinstance(values, list) else values
        rows.append(dict(key=field, label=name, detail=text.replace("0x", "$")))
    return rows


def run_native(tmp, source, *args):
    context = Path(tmp) / "page.yaze"
    if context.is_file():
        args = (*args, f"--project-context={context}")
    binary = Path.home() / ".local/yaze/daily/current/z3ed"
    if args[0] in ("dungeon-render", "dungeon-describe-room", "gfx-import", "gfx-sheet-inventory", "gfx-export",
                   "dungeon-doctor", "dungeon-room-states", "dungeon-minecart-route", "dungeon-get-entrance", "dungeon-list-custom-collision"):
        override = os.environ.get("YAZE_PENCIL_ROOM_Z3ED")
        if override:
            binary = Path(override)
            if not binary.is_absolute():
                raise Conflict()
    output = subprocess.check_output(
        ["/usr/bin/nice", "-n", "15", str(binary),
         *args, f"--rom={source}", "--experimental-page-tile16", "--format=json"],
        cwd=tmp, env={"HOME": tmp, "TMPDIR": tmp, "PATH": os.defpath,
                      "XDG_CONFIG_HOME": tmp}, timeout=15,
        stdin=subprocess.DEVNULL, stderr=subprocess.PIPE)
    return json.loads(output)


def check_properties(home, rom, area, proposed, expected, *, root, config):
    if (not isinstance(proposed, dict) or not proposed or not isinstance(expected, dict)
            or proposed.keys() != expected.keys() or not proposed.keys() <= PROPERTY_FIELDS.keys()):
        raise ValueError()
    args = ["overworld-set-area-properties", f"--map=0x{area:02X}"]
    for key, value in sorted(proposed.items()):
        if (type(value) is not int or not 0 <= value <= PROPERTY_FIELDS[key][1]
                or type(expected[key]) is not int or value == expected[key]):
            raise ValueError()
        flag = key.removesuffix("_p0").replace("_", "-")
        args.append(f"--{flag}=0x{value:X}")
    if any(key.endswith("_p0") for key in proposed):
        args.append("--phase=0")
    with tempfile.TemporaryDirectory(dir=home) as tmp:
        source = prepare_native(tmp, home, root, rom, config)
        result = run_native(tmp, source, *args)["Overworld Area Properties"]
        if (result["write"] is not False or result["write_status"] != "dry-run"
                or result["verified_reload"] is not True or source.read_bytes() != rom
                or int(result["screen_id"], 16) != area or result["sync_children"]
                or result["changes"].keys() != proposed.keys()):
            raise Conflict()
        for key, change in result["changes"].items():
            if int(change["before"], 16) != expected[key] or int(change["after"], 16) != proposed[key]:
                raise Conflict()
        return int(result["parent_map"], 16)


def sprite_record(value):
    if not isinstance(value, dict) or set(value) != {"code", "x", "y"}:
        raise ValueError()
    code, x, y = value["code"], value["x"], value["y"]
    if (any(type(v) is not int for v in (code, x, y))
            or not (0 <= code < 256 and 0 <= x < 64 and 0 <= y < 64)):
        raise ValueError()
    return code, x, y


def check_sprite(tmp, source, area, draft):
    """Coordinates are Tile16 units relative to the parent, as in z3ed."""
    phase, index = draft["phase"], draft["index"]
    if type(phase) is not int or phase not in range(3) or type(index) is not int:
        raise ValueError()
    old, new = draft["expected"], draft["proposed"]
    adding = not old
    if (not isinstance(old, dict) or not isinstance(new, dict) or old == new
            or (index != -1 if adding else index < 0)):
        raise ValueError()
    command = "overworld-add-sprite" if adding else (
        "overworld-move-sprite" if new else "overworld-remove-sprite")
    args = [command, f"--screen=0x{area:02X}", f"--phase={phase}"]
    if old:
        original = sprite_record(old)
        args.extend([f"--index={index}", f"--expect-id=0x{original[0]:02X}"])
    if new:
        proposed = sprite_record(new)
        code, x, y = proposed
        args.extend([f"--x={x}", f"--y={y}", f"--id=0x{code:02X}"])
    result = run_native(tmp, source, *args)
    if (result["mode"] != "dry-run" or result["write_status"] != "dry-run"
            or result["strategy"] != "native-save" or result["action"] != command
            or result["phase"] != phase or int(result["parent_area"], 16) != area
            or int(result["requested_screen"], 16) != area
            or result.get("placement_severity") == "error"):
        raise Conflict()

    def entries(rows):
        values = []
        for i, row in enumerate(rows):
            if row["index"] != i:
                raise Conflict()
            x, y = map(int, row["tile"].strip("()").split(","))
            values.append((int(row["sprite_id"], 16), x, y))
        return values

    planned = entries(result["list_before"])
    if adding:
        planned.append(proposed)
    else:
        if index >= len(planned) or planned[index] != original:
            raise Conflict()
        if new:
            planned[index] = proposed
        else:
            del planned[index]
    if planned != entries(result["list_after"]):
        raise Conflict()
    return command


def stage_sprite(home, root, project, rom, area, version, draft, config):
    if draft["version"] != version or draft["page"] != area:
        raise Conflict()
    with tempfile.TemporaryDirectory(dir=home) as tmp:
        source = prepare_native(tmp, home, root, rom, config)
        try:
            command = check_sprite(tmp, source, area, draft)
        except subprocess.CalledProcessError as exc:
            reason = "Yaze could not verify this sprite edit. Check the phase, ID and tile."
            if b"Placement at" in (exc.stderr or b"") + (exc.stdout or b""):
                reason = "Yaze rejected this placement. Choose another tile."
            return dict(area=area, staged=0, outcome="rejected", reason=reason)
        if source.read_bytes() != rom:
            raise Conflict()
    if (root / "project.yaze").read_bytes() != project or (root / "rom").read_bytes() != rom:
        raise Conflict()
    packet = dict(schema="yaze.ipad.sprite_review.v1", version=version, owner=area,
                  command=command, phase=draft["phase"], index=draft["index"],
                  expected=draft["expected"], proposed=draft["proposed"])
    data = json.dumps(packet, sort_keys=True).encode()
    publish(home / "sync" / str(area) / "sprites" / (digest(data) + ".json"), data)
    return dict(area=area, staged=1, outcome="review", owner=area)


def stage_properties(home, root, project, rom, area, version, draft, config):
    if draft["version"] != version or draft["page"] != area:
        raise Conflict()
    proposed, expected = draft["proposed"], draft["expected"]
    try:
        owner = check_properties(home, rom, area, proposed, expected, root=root, config=config)
    except subprocess.CalledProcessError as exc:
        # Only return fixed messages. Native diagnostics may contain local paths.
        output = (exc.stdout or b"") + (exc.stderr or b"")
        reason = "Yaze could not verify this combination. Revise the values and queue again."
        if b"exceeds max palette set" in output:
            reason = "Area palette is outside the project palette sets."
        elif b"exceeds main palette count" in output:
            reason = "Main palette is outside the project palette range. FF inherits the palette."
        return dict(area=area, staged=0, outcome="rejected", reason=reason)
    if (root / "project.yaze").read_bytes() != project or (root / "rom").read_bytes() != rom:
        raise Conflict()
    packet = dict(schema="yaze.ipad.property_review.v1", version=version, page=area,
                  owner=owner, proposed=proposed, expected=expected)
    data = json.dumps(packet, sort_keys=True).encode()
    publish(home / "sync" / str(area) / "properties" / (digest(data) + ".json"), data)
    return dict(area=area, staged=len(proposed), outcome="review", owner=owner)


def area_context(home, rom, decoder, area, version, project, *, root, config):
    parents = world_layout(rom, decoder)
    cache = home / "sync" / str(parents[area]) / "context.json"
    if cache.exists():
        prior = json.loads(cache.read_bytes())
        if prior.get("version") == version and prior.get("schema") == 4:
            return prior
    with tempfile.TemporaryDirectory(dir=home) as tmp:
        source = prepare_native(tmp, home, root, rom, config)

        summaries = {}
        catalog = [dict(kind="Sprite", code=i, name="") for i in range(256)]

        def inspect(*args):
            result = run_native(tmp, source, *args)
            if args[0] == "overworld-list-sprites":
                for record in result["Overworld Sprites"]["sprites"]:
                    code = int(record["sprite_id"], 16)
                    if 0 <= code < len(catalog):
                        catalog[code]["name"] = record["name"]
            if args[0] == "overworld-describe-map":
                page = int(result["screen_id"], 16)
                summaries[page] = result
            return result

        pins = area_entities(parents, area, inspect)
        properties = {}
        for page, summary in summaries.items():
            owner = page
            if parents[page] != page:
                # z3ed selects the owner according to native screen appearance.
                # Ask the writer itself instead of guessing from geography.
                try:
                    probe = run_native(tmp, source, "overworld-set-area-properties",
                                       f"--map=0x{page:02X}", "--animated-gfx=" + summary["animated_gfx"])
                    report = probe["Overworld Area Properties"]
                    owner = int(report["parent_map"], 16)
                    if (owner not in (page, parents[page]) or report["write"] is not False
                            or report["verified_reload"] is not True):
                        continue
                except subprocess.SubprocessError:
                    continue
            properties[str(page)] = property_rows(page, summaries[owner], owner)
        label_entities(pins + catalog, project)
        data = dict(schema=4, version=version, parents=parents, pins=pins, properties=properties,
                    spriteNames=[entry["name"] for entry in catalog])
        publish(cache, json.dumps(data).encode())
        return data


def library_catalog(inspect, project):
    # The graphics usage table includes non-room rows. Use the dungeon reader
    # for the actual room domain and the inventory for sheet IDs only.
    rows = inspect("dungeon-find", "--kind=header")["Dungeon Find"]["rows"]
    rooms = [dict(id=int(r["room"], 16), name=r["room_name"],
                  detail="Dark room" if r["is_dark"] else "") for r in rows]
    inventory = inspect("gfx-sheet-inventory")["sheets"]
    sheets = [dict(id=r["gfx"], name=r["kind"], detail="") for r in inventory]
    labels = {}
    section = None
    for line in project.decode().splitlines():
        line = line.strip()
        if line.startswith("["):
            section = line
        elif section in ("[labels_room]", "[labels_graphics]", "[labels_room_group]") and "=" in line:
            key, value = line.split("=", 1)
            if value.strip():
                labels[section, key.strip()] = value.strip()[:160]
    for group, entries in (("room", rooms), ("graphics", sheets)):
        for entry in entries:
            n = entry["id"]
            for key in (str(n), f"0x{n:02X}", f"0x{n:03X}"):
                if (f"[labels_{group}]", key) in labels:
                    entry["name"] = labels[f"[labels_{group}]", key]
                    break
            if group == "room":
                entry["detail"] = " · ".join(filter(None, [
                    labels.get(("[labels_room_group]", str(n))), entry["detail"]]))
    return dict(rooms=rooms, sheets=sheets)


def room_art(render, objects):
    """Send only derived PNGs, palette rows and references from this render."""
    art = render.get("object_art")
    if not art:  # Older z3ed. Keep room browsing available.
        return None
    placements = art["placements"]
    slots = art["slots"]
    colors = art["colors"]
    frame = render.get("animated_frame", 0)
    if (len(placements) != len(objects) or len(colors) != 128 or len(slots) != 10
            or frame not in range(3) or any(type(c) is not int or not 0 <= c <= 32767 for c in colors)):
        raise Conflict()
    windows = {-2: "Room override", -1: "Global", 0: "Light World", 1: "Dark World",
               2: "Special", 3: "Dungeon", 4: "Minish"}
    pages = {}
    refs = []

    def rgb(word):
        return tuple((v << 3) | (v >> 2) for v in ((word >> n) & 31 for n in (0, 5, 10)))

    words = base64.b64decode(art.get("finalWords", ""), validate=True)
    if words and len(words) != 16384:
        raise Conflict()
    # Include layout and door palettes without counting them as object uses.
    extra = {int.from_bytes(words[i:i+2], "little") & 0x1fff for i in range(0, len(words), 2)}
    for index, (obj, trace) in enumerate(zip(objects, placements)):
        if obj["index"] != index or any(obj[k] != trace[k] for k in ("id", "x", "y")):
            raise Conflict()
        groups = {}
        for word in list(trace["words"]) + (sorted(w for w in extra if not w & 512) if index == 0 else []):
            if type(word) is not int or not 0 <= word < 8192 or word & 512:
                raise Conflict()
            char, row = word & 511, word >> 10
            slot, tile = divmod(char, 64)
            # Animation DMA replaces the last row of slot 6 and first row of 7.
            source = slot
            if 0x1B0 <= char < 0x1D0:
                source = 8 if char < 0x1C0 else 9
                tile = frame * 16 + char % 16
            binding = slots[source]
            if binding["sheet"] < 0 or binding["world"] not in windows:
                continue
            key = source, row
            if key not in pages:
                pixels = base64.b64decode(binding["pixels"], validate=True)
                if len(pixels) != 4096 or max(pixels) > 15:
                    raise Conflict()
                # Mask the part replaced by animation in assembled static slots.
                if source == 6:
                    pixels = pixels[:3072] + bytes(1024)
                elif source == 7:
                    pixels = bytes(1024) + pixels[1024:]
                palette = colors[row * 16:row * 16 + 16]
                image = Image.frombytes("P", (128, 32), pixels)
                image.putpalette([v for color in palette for v in rgb(color)])
                image.info["transparency"] = 0
                pages[key] = dict(slot=slot, sheet=binding["sheet"], window=windows[binding["world"]],
                                  row=row, colors=palette, frame=frame if source >= 8 else None,
                                  image=base64.b64encode(image_data(image.convert("RGBA"))).decode())
            if word in trace["words"]:
                groups.setdefault(key, []).append(tile)
        refs.append(groups)
    ids = {key: n for n, key in enumerate(pages)}
    # Slot pixels are assembled display indices. Keep the source raster separate
    # so a transparent pixel can be repainted in the correct palette half.
    sheets, assembly = {}, []
    if all("cells" in p for p in placements) and all("source" in s for s in slots):
        for (source, row), page in pages.items():
            s = slots[source]
            raster = base64.b64decode(s["source"], validate=True)
            high = int(s["high"], 16)
            if len(raster) != 4096 or max(raster) > 15 or not 0 <= high < (1 << 64):
                raise Conflict()
            page["upper"] = [i for i in range(64) if high >> i & 1]
            if source not in sheets:
                limit = 15 if max(raster) > 7 else 7
                if s["world"] != -2 and s["sheet"] in (113, 114, *range(218, 223)):
                    limit = 3
                sheets[source] = dict(indices=s["source"], fingerprint=digest(raster), limit=limit)
            page["backing"] = list(sheets).index(source)
        for trace in placements:
            cells = []
            for value in trace["cells"]:
                if type(value) is not int or not 0 <= value < (1 << 30):
                    raise Conflict()
                char, row = (value >> 12) & 511, (value >> 24) & 7
                source, tile = divmod(char, 64)
                if 0x1B0 <= char < 0x1D0:
                    source = 8 if char < 0x1C0 else 9
                    tile = frame * 16 + char % 16
                if (source, row) not in ids:
                    continue
                cells.append(dict(x=value & 63, y=(value >> 6) & 63,
                                  page=ids[source, row], tile=tile, flip=(value >> 21) & 3,
                                  layer=value >> 27))
            assembly.append(cells)
    return dict(finalWords=art.get("finalWords"), merge=art.get("merge"),
                palette=art["palette"], pages=list(pages.values()),
                paletteOverride="palette_override" in (render.get("wall_kit_profile") or {}),
                sheets=list(sheets.values()), assembly=assembly,
                placements=[[dict(page=ids[k], tiles=sorted(set(v))) for k, v in group.items()]
                            for group in refs])


def construction_packet(info, render, objects):
    # Legacy tools can still provide a read-only reference.
    if "construction_catalog" not in info:
        return None
    rows = []
    for o in info["objects"]:
        if o.get("coordinate_space") != "room_tile8":
            continue
        i = len(rows)
        if (i >= len(objects) or o["stream_index"] != i or
                type(o["stream_layer"]) is not int or not 0 <= o["stream_layer"] <= 2 or
                type(o["size"]) is not int or not 0 <= o["size"] <= 255 or
                (rows and rows[-1]["layer"] > o["stream_layer"])):
            raise Conflict()
        row = dict(index=i, layer=o["stream_layer"], size=o["size"],
                   kind=int(o["object_id"], 16), x=o["x"], y=o["y"],
                   options=o["stream_options"], both=o["stream_both"],
                   valid=o["stream_valid"], source=o["name_source"],
                   interaction=o.get("interaction_note"))
        if o["is_expanded"]:
            row.update(expanded=int(o["expanded_id"], 16), flags=o["expanded_flags"],
                       slug=o["expanded_slug"], parameter=o.get("param_name"))
        rows.append(row)
    if len(rows) != len(objects):
        raise Conflict()
    kit = render.get("wall_kit_profile") or {}
    return dict(rows=rows, catalog=info["construction_catalog"],
                profile=render.get("wall_profile_source", "unknown"),
                kit=kit.get("profile_id"), kitName=kit.get("kit_name"))


def abyss_preview(inspect, work, ident, path):
    # Only the paired snapshot may supply GBC artwork. Never look in a local checkout.
    folder = work / "compiler-source/Dungeons/Data/abyss_gbc"
    if not all((folder / name).is_file() for name in ("coverage.json", "styles.json")):
        raise Conflict()
    styles = json.loads((folder / "styles.json").read_bytes())
    coverage = json.loads((folder / "coverage.json").read_bytes())
    if digest(json.dumps(styles, sort_keys=True, separators=(",", ":")).encode()) != coverage.get("styles_sha256"):
        raise Conflict()
    report = inspect("dungeon-render", f"--room=0x{ident:X}", f"--output={path}",
                     "--abyss-gbc", f"--abyss-dir={folder}")
    binding = report.get("abyss_gbc") or {}
    style = binding.get("style")
    if (int(report["room_id"], 16) != ident or "graphics_entrance_id" in report
            or not style or not binding.get("assigned") or not binding.get("generated")
            or not binding.get("palette_colors") or not binding.get("sheets_overridden")):
        raise Conflict()
    return dict(abyssStyle=style, defaultEntrance=int(report.get("default_entrance_id", "-1"), 16),
                incomplete=bool(report.get("project_objects_without_data")))


def check_room_profile(work, ident, render):
    # A missing kit may silently produce a complete-looking Global raster.
    data = work / ROOM_DATA
    manifest = data / "wall_profiles/wall_profiles.json"
    if not manifest.is_file():
        return  # Other readers also use library_preview without a paired room.
    spec = json.loads(manifest.read_bytes())
    if not spec.get("groups") or not spec.get("profiles"):
        raise Conflict()
    for group in spec["groups"]:
        if group.get("world") == "abyss" or f"{ident:03X}" not in group["rooms"]:
            continue
        profile = next((p for p in spec["profiles"] if p["name"] == group["profile"]), None)
        actual = render.get("wall_kit_profile") or {}
        if not profile or actual.get("profile_name") != profile["name"]:
            raise Conflict()
        kit = profile.get("kit")
        if kit and (actual.get("kit_name") != kit or not re.fullmatch(r"[\w-]+", kit)
                    or not (data / "kits" / (kit + ".kit.json")).is_file()):
            raise Conflict()


def library_preview(inspect, work, kind, ident, variant):
    path = work / "preview.png"
    if kind == "room" and variant == -2:
        result = abyss_preview(inspect, work, ident, path)
        size = (512, 512)
    elif kind == "room":
        # The picker selects graphics. Dungeon-map candidates may enter a
        # different room, so verify membership rather than claiming a direct door.
        flags = [] if variant == -1 else [f"--graphics-entrance=0x{variant:X}"]
        room = f"--room=0x{ident:X}"
        try:
            render_data = inspect("dungeon-render", room, f"--output={path}", "--object-art", *flags)
        except subprocess.CalledProcessError as exc:
            if b"not staged (null header)" in (exc.stderr or b"") + (exc.stdout or b""):
                return dict(unavailable="unstaged")
            raise
        if (int(render_data["room_id"], 16) != ident
                or (not flags and "graphics_entrance_id" in render_data)
                or (flags and int(render_data.get("graphics_entrance_id", "-1"), 16) != variant)):
            raise Conflict()
        check_room_profile(work, ident, render_data)
        from tablet_mechanics import mechanics
        from tablet_room_systems import room_systems
        try:
            info = inspect("dungeon-describe-room", room, "--include-objects", "--include-relationships",
                           "--include-staircase-resolution")
        except subprocess.CalledProcessError:
            info = inspect("dungeon-describe-room", room, "--include-objects")
        if info["room_id"] != ident:
            raise Conflict()
        objects = [dict(id=int(obj["object_id"], 16), name=obj["name"],
                        x=obj["x"], y=obj["y"], index=obj["stream_index"])
                   for obj in info["objects"] if obj.get("coordinate_space") == "room_tile8"]
        props = info["properties"]
        entries = [int(e["entrance_id"], 16) for e in render_data["entrance_candidates"]]
        if flags and variant not in entries:
            raise Conflict()
        door_rows = [dict(index=d["index"], direction=d["direction"], position=d["position"],
                          type=int(d["type_id"], 16), name=d["type"], x=d["tile_x"], y=d["tile_y"])
                     for d in info["doors"]]
        actors = [dict(sprite=int(r["sprite_id"], 16), name=r["name"], x=r["x"], y=r["y"])
                  for r in info["sprites"]]
        from room_shapes_doctor import room_shapes_doctor
        result = dict(shapeCheck=room_shapes_doctor(inspect, ident),
                      systems=room_systems(info, inspect), mechanics=mechanics(info), construction=construction_packet(info, render_data, objects),
                      objects=objects, actors=actors, doorRows=door_rows, entrances=entries, art=room_art(render_data, objects),
                      entranceSource=render_data.get("default_entrance_source", "unknown"),
                      defaultEntrance=int(render_data.get("default_entrance_id", "-1"), 16),
                      blockset=int(render_data["main_blockset"], 16), palette=props["palette"],
                      sprites=len(info["sprites"]), doors=len(info["doors"]),
                      slots=[int(s["sheet"], 16) for s in render_data["slots"]],
                      incomplete=bool(render_data.get("project_objects_without_data")))
        if result["incomplete"]:
            result["art"] = None
        from tablet_route_packet import room_routes
        result["routePackets"] = room_routes(inspect, info, variant)
        size = (512, 512)
    else:
        window = ("lw", "dw", "special", "dungeon", "minish")[variant]
        # z3ed rejects an explicit window on global sheets. Never fall back to
        # a different world if a requested window fails.
        flags = [f"--world={window}"] if 0xDF <= ident <= 0xFE else []
        report = inspect("gfx-export", f"--sheet=0x{ident:X}", "--palette=gray",
                         f"--png={path}", *flags)
        if (int(report["sheet"], 16) != ident or report.get("world") != (window if flags else None)):
            raise Conflict()
        result = dict(window=window if flags else "global")
        size = (128, 32)
    with Image.open(path) as img:
        if img.size != size or img.format != "PNG":
            raise Conflict()
        if kind == "sheet":
            result["sheetDigest"] = digest(img.tobytes()) if img.mode == "P" else None
            result["sheetChecked"] = True
            if img.mode == "P":
                from tablet_sheet_policy import indexed_art
                result["art"] = indexed_art(report, img.tobytes(), result["window"], ident)
        # Reencode pixels without export metadata or filesystem information.
        png = image_data(img.convert("RGBA"))
    return dict(result, image=base64.b64encode(png).decode())


def object_sheet_review(room, proposal):
    """Build a reviewed-source candidate, never a project or ROM write."""
    index = proposal["occurrence"]
    art = room.get("art")
    changes = proposal["changes"]
    if (room.get("incomplete") or not art or type(index) is not int or not 0 <= index < len(art["assembly"])
            or not isinstance(changes, list) or not 1 <= len(changes) <= 256):
        raise Conflict()
    allowed = {(cell["page"], cell["tile"]) for cell in art["assembly"][index]}
    sheets = {}
    for change in changes:
        page_id, tile = change["page"], change["tile"]
        if type(page_id) is not int or type(tile) is not int or (page_id, tile) not in allowed:
            raise Conflict()
        page = art["pages"][page_id]
        # Identical indexed rasters may belong to different windows or sheets.
        if (change.get("window") != page["window"] or type(change.get("sheet")) is not int
                or change["sheet"] != page["sheet"]):
            raise Conflict()
        source = art["sheets"][page["backing"]]
        raw = base64.b64decode(source["indices"], validate=True)
        after = base64.b64decode(change["after"], validate=True)
        if (len(raw) != 4096 or digest(raw) != change["fingerprint"]
                or len(after) != 64 or max(after) > source["limit"]):
            raise Conflict()
        identity = page["window"], page["sheet"]
        entry = sheets.setdefault(identity, dict(before=digest(raw), original=raw, raster=bytearray(raw),
                                                 tiles=set(), colors=page["colors"], upper=set(page.get("upper", [])),
                                                 limit=source["limit"], row=page["row"]))
        if tile in entry["tiles"] or entry["before"] != digest(raw):
            raise Conflict()
        entry["tiles"].add(tile)
        for i, value in enumerate(after):
            offset = (tile // 16 * 8 + i // 8) * 128 + tile % 16 * 8 + i % 8
            entry["raster"][offset] = value
    results = []
    for (window, sheet), entry in sheets.items():
        data = bytes(entry["raster"])
        if digest(data) == entry["before"]:
            raise Conflict()
        # Retain index order even when two palette entries have identical RGB.
        img = Image.frombytes("P", (128, 32), data)
        img.putpalette([((v << 3) | (v >> 2)) for word in entry["colors"]
                        for v in [(word >> n) & 31 for n in (0, 5, 10)]])
        png = image_data(img)
        with Image.open(io.BytesIO(png)) as check:
            if check.mode != "P" or check.tobytes() != data:
                raise Conflict()
        # The comparison uses the room palette half, including high inks.
        # The individual indexed file preserves every original index.
        comparison = Image.new("RGB", (256, 32))
        for n, raw in enumerate((entry["original"], data)):
            shown = bytearray(raw)
            for i, ink in enumerate(raw):
                if 0 < ink < 8 and (i // 1024 * 16 + i % 128 // 8) in entry["upper"]:
                    shown[i] += 8
            page = Image.frombytes("P", (128, 32), bytes(shown))
            page.putpalette(img.getpalette())
            comparison.paste(page.convert("RGB"), (n * 128, 0))
        results.append(dict(sheet=sheet, window=window, before=entry["before"], after=digest(data),
                            tiles=sorted(entry["tiles"]), limit=entry["limit"], row=entry["row"],
                            png=png, pngDigest=digest(png), comparison=comparison))
    return results


def _library_packet(kind, ident, variant, payload, inspect, work, project, rom, version):
    if kind == "room" and variant != -2:
        payload["roomBinding"] = 2
    if kind in ("room", "sheet"):
        from tablet_sheet_policy import annotate
        annotate(payload.get("art"), inspect, work, project, rom, version)
    return dict(version=version, kind=kind, id=ident, variant=variant, **payload)


def stage_object_art(home, root, project, rom, area, version, proposal, config):
    key = proposal["room"]
    ident, variant = key["id"], key["variant"]
    if (key.get("version") != version or key["kind"] != "room"
            or type(ident) is not int or not 0 <= ident < 336
            or type(variant) is not int or not -1 <= variant <= 255):
        raise Conflict()
    with tempfile.TemporaryDirectory(dir=home) as tmp:
        source = prepare_native(tmp, home, root, rom, config, project)
        def inspect(*args):
            return run_native(tmp, source, *args)

        room = library_preview(inspect, Path(tmp), "room", ident, variant)
        sheets = object_sheet_review(room, proposal)
        # A preloaded iPad may be the first reader of this entrance. Keep
        # the precise render used for validation available for Mac review.
        binding = _library_packet("room", ident, variant, room, inspect,
                                  Path(tmp), project, rom, version)
        if source.read_bytes() != rom:
            raise Conflict()
        package = Path(tmp) / "review"
        package.mkdir()
        if not 1 <= len(sheets) <= 80:
            raise Conflict()
        comparison = Image.new("RGB", (256, 32 * len(sheets)))
        for n, item in enumerate(sheets):
            comparison.paste(item.pop("comparison"), (0, n * 32))
            item["file"] = f"{n}-sheet-{item['sheet']:02X}.png"
            target = package / item["file"]
            target.write_bytes(item.pop("png"))
            item["status"] = "review_only"
            if item["window"] == "Global" and item["limit"] == 7:
                try:
                    report = run_native(tmp, source, "gfx-import", f"--sheet=0x{item['sheet']:X}",
                                        f"--png={target}", "--dry-run")
                    if (report.get("mode") == "dry-run" and not report.get("reserved_sheet")
                            and sorted(report.get("changed_tile8_ids", [])) == item["tiles"]):
                        item["status"] = "preview_verified"
                except subprocess.CalledProcessError as exc:
                    if b"reserved" in (exc.stdout or b"") + (exc.stderr or b""):
                        item["status"] = "reserved"
        if source.read_bytes() != rom:
            raise Conflict()
        preview = image_data(comparison)
        (package / "preview.png").write_bytes(preview)
        record = dict(schema="yaze.ipad.object_art_review.v1", version=version,
                      target="dungeon", room=ident, entrance=variant, previewDigest=digest(preview),
                      object=room["objects"][proposal["occurrence"]], sheets=sheets)
        manifest = json.dumps(record, sort_keys=True).encode()
        (package / "review.json").write_bytes(manifest)
        if (root / "project.yaze").read_bytes() != project or (root / "rom").read_bytes() != rom:
            raise Conflict()
        publish(home / "sync" / "library" / f"room-{ident}-{variant}.json",
                json.dumps(binding).encode())
        dest = home / "sync" / "object-art" / digest(manifest)
        dest.parent.mkdir(parents=True, exist_ok=True)
        if not dest.exists():
            package.rename(dest)
        for path in package.iterdir() if package.exists() else ():
            if (dest / path.name).read_bytes() != path.read_bytes():
                raise Conflict()
    return dict(area=area, staged=len(sheets), outcome="review", receipt=digest(manifest),
                room=key, occurrence=proposal["occurrence"],
                reviewOnly=sum(item["status"] != "preview_verified" for item in sheets))


def dungeon_squares(inspect, work, project, rom):
    result = inspect("dungeon-pause-map-export", "--slot=all", "--include-templates",
                     "--include-chests", f"--out={work / 'pause.json'}")
    data = result["Pause Map Export"]["export"]
    n = data["tile16_layout"]["template_count"]
    if n not in (186, 256) or sorted(d["slot"] for d in data["dungeons"]) != list(range(14)):
        raise Conflict()

    def grid25(rows):
        grid = [[int(x, 16) for x in row.split()] for row in rows]
        if len(grid) != 5 or any(len(row) != 5 for row in grid):
            raise Conflict()
        return bytes(v for row in grid for v in row)

    floors = []
    for dungeon in data["dungeons"]:
        meta = dungeon["metadata"]
        if len(dungeon["floors"]) != meta["nbr_of_basement"] + meta["nbr_of_floor"]:
            raise Conflict()
        for ordinal, floor in enumerate(dungeon["floors"]):
            rooms = grid25(floor["rows"])
            shapes = grid25(meta["shape_rows"][ordinal])
            if any((s != 255 if r == 15 else s >= n) for r, s in zip(rooms, shapes)):
                raise Conflict()
            floors.append(dict(slot=dungeon["slot"], ordinal=ordinal, name=floor["name"],
                               basements=meta["nbr_of_basement"], rooms=list(rooms), shapes=list(shapes)))

    # ComposeTile16 addresses four sheets at 212 with the low eight bits.
    sheets = []
    for ident in range(212, 216):
        path = work / f"{ident}.png"
        info = inspect("gfx-export", f"--sheet=0x{ident:X}", "--palette=gray", f"--png={path}")
        with Image.open(path) as img:
            if int(info["sheet"], 16) != ident or img.mode != "P" or img.size != (128, 32):
                raise Conflict()
            img.putpalette([v for level in (0, 115, 140, 165, 185, 210, 230, 255) for v in [level]*3])
            sheets.append(img.copy())
    atlas = Image.new("RGB", (256, ((n+15)//16)*16))
    for i in range(n):
        words = data["templates"][f"{i:02X}"]
        if len(words) != 4:
            raise Conflict()
        for q, word in enumerate(words):
            value = int(word, 16)
            x, y = value % 16 * 8, (value >> 4) % 4 * 8
            tile = sheets[(value >> 6) % 4].crop((x, y, x+8, y+8))
            if value & 0x4000:
                tile = tile.transpose(Image.Transpose.FLIP_LEFT_RIGHT)
            if value & 0x8000:
                tile = tile.transpose(Image.Transpose.FLIP_TOP_BOTTOM)
            atlas.paste(tile.convert("RGB"), (i%16*16 + q%2*8, i//16*16 + q//2*8))
    identity = dict(project=digest(project), rom=digest(rom),
                    templates=digest(json.dumps(data["templates"], sort_keys=True).encode()),
                    artwork=digest(b"".join(img.tobytes() for img in sheets)))
    return dict(floors=floors, count=n, identity=identity,
                image=base64.b64encode(image_data(atlas)).decode())


def dialogue_library(inspect, work, root, rom, config):
    """Literal references are leads. Runtime conditions and script overrides can differ."""
    path = work / "messages.json"
    inspect("message-export-bundle", "--range=vanilla", f"--output={path}")
    messages = {m["id"]: dict(id=m["id"], text=m.get("parsed") or m["text"], bank="ROM")
                for m in json.loads(path.read_bytes())["messages"]}
    from tablet_actor_actions import actor_script
    actor_scripts = []
    refs = set()
    # Use only the paired compiler source. Do not mix in source-native, backup
    # trees or unrelated adjacent workspaces.
    code = root / "compiler-source"
    if config.get("code_folder") == "compiler-source":
        def local(p):
            if not p.resolve().is_relative_to(root) or p.is_symlink():
                raise Conflict()
            return p.read_text(encoding="utf-8", errors="replace")

        bundle = code / "Data/dialogue/expanded_messages.json"
        if bundle.is_file():
            data = json.loads(local(bundle))
            if data["format"] != "yaze-message-bundle":
                raise Conflict()
            for m in data["messages"]:
                if m["bank"] != "expanded":
                    continue
                n = 0x18D + m["id"]
                if n in messages or not 0x18D <= n <= 65535:
                    raise Conflict()
                messages[n] = dict(id=n, text=m.get("parsed") or m["text"], bank="Compiler source")
        sprites = code / "Sprites"
        registry = sprites / "sprite_registry_ids.asm"
        symbols = dict(re.findall(r"(?m)^\s*(Sprite_\w+)\s*=\s*\$([\da-fA-F]+)\b",
                                  local(registry) if registry.is_file() else ""))
        for file in sorted(sprites.rglob("*.asm")):
            if any(x.startswith(".") for x in file.relative_to(sprites).parts):
                continue
            source = "\n".join(line.partition(";")[0] for line in local(file).splitlines())
            ids = set(re.findall(r"(?m)^\s*!SPRID\s*=\s*(\$[\da-fA-F]+|Sprite_\w+)\s*$", source))
            if len(ids) != 1:
                continue
            token = ids.pop()
            code_id = token[1:] if token.startswith("$") else symbols.get(token)
            if not code_id or int(code_id, 16) > 255:
                continue
            actor_scripts.append(actor_script(int(code_id, 16), file.relative_to(code).as_posix(), source))
            for literal in re.findall(r"%Show(?:Unconditional|Solicited|OnContact)Message\(\s*\$([\da-fA-F]+)\s*\)", source):
                refs.add((int(code_id, 16), file.stem, int(literal, 16)))

    links = [dict(sprite=i, name=name, message=m) for i, name, m in sorted(refs)]
    chests = []
    # $08:C2DD is the native receipt lookup, not an arbitrary item-ID map.
    # Preserve an empty entry and never infer script-only or custom awards.
    for room in inspect("dungeon-list-chests")["Dungeon Chests"]["rooms"]:
        for c in room["chests"]:
            item = int(c["item_id"], 16)
            target = None
            if (c.get("item_name_source") == "vanilla_receipt" and 0 <= item < 76
                    and item not in (0x17, 0x38, 0x39) and rom[0x445c1:0x445c4] == b"\xb9\xdd\xc2"):
                start = 0x442DD + item * 2
                n = int.from_bytes(rom[start:start+2], "little")
                if n != 65535 and n in messages:
                    target = n
            chests.append(dict(room=int(room["room_id"], 16), index=c["index"], item=item,
                               name=c["item_name"], message=target))
    rows = sorted(messages.values(), key=lambda m: m["id"])
    return dict(messages=rows, spriteLinks=links, chestLinks=chests, actorScripts=actor_scripts,
                dialogueRevision=digest(json.dumps([rows, links, chests], sort_keys=True).encode()))


def _read_local_source(root, config, path):
    if config.get("code_folder") != "compiler-source":
        raise Conflict()
    if path.is_symlink() or not path.resolve().is_relative_to(root):
        raise Conflict()
    return path.read_text(encoding="utf-8", errors="replace")


def _parse_story_events(markdown):
    events = []
    for line in markdown.splitlines():
        if not line.startswith("|"):
            continue
        cells = [cell.strip() for cell in line.strip().strip("|").split("|")]
        if len(cells) < 9 or not re.fullmatch(r"EV-\d+", cells[0]):
            continue
        events.append(dict(
            id=cells[0], name=cells[1], flags=cells[2], locations=cells[3],
            scripts=cells[4], textIds=cells[5], evidence=cells[6],
            verified=cells[7], notes=cells[8],
        ))
    return events


def planning_library(root, config):
    """Read-only Oracle planning data from the paired compiler-source tree."""
    locations = []
    events = []
    claims = []
    room_states = []
    dungeons = []
    if config.get("code_folder") == "compiler-source":
        code = root / "compiler-source"
        data_dir = code / "Data"
        registry = data_dir / "location_registry.json"
        if registry.is_file():
            raw = json.loads(_read_local_source(root, config, registry))
            for section, kind in (
                ("dungeons", "dungeon"), ("shrines", "shrine"),
                ("fortress", "fortress"), ("caves", "cave"),
                ("special", "special"), ("houses", "house"),
                ("fairy_fountains", "fairy"),
            ):
                entries = raw.get(section)
                if not isinstance(entries, dict):
                    continue
                for key, value in sorted(entries.items()):
                    if not isinstance(value, dict):
                        continue
                    boss_info = value.get("boss")
                    boss = boss_info.get("name", "") if isinstance(boss_info, dict) else str(boss_info or "")
                    rooms = []
                    if isinstance(value.get("rooms"), dict):
                        for room_hex, room_val in sorted(value["rooms"].items()):
                            rname = room_val.get("name", "") if isinstance(room_val, dict) else str(room_val or "")
                            rfloor = room_val.get("floor", "") if isinstance(room_val, dict) else ""
                            rooms.append(dict(roomId=str(room_hex), name=str(rname), floor=str(rfloor)))
                    locations.append(dict(
                        id=str(key), kind=kind, name=str(value.get("name") or key),
                        entrance=str(value.get("entrance_id") or value.get("entrance") or ""),
                        entranceRoom=str(value.get("entrance_room") or ""),
                        owScreen=str(value.get("ow_screen") or ""),
                        blockset=value.get("blockset") if type(value.get("blockset")) is int else None,
                        palette=value.get("palette") if type(value.get("palette")) is int else None,
                        theme=str(value.get("theme") or ""),
                        boss=boss,
                        dungeonItem=str(value.get("dungeon_item") or ""),
                        bigChestRoom=str(value.get("big_chest_room") or ""),
                        rooms=rooms,
                    ))
        story = data_dir / "planning" / "Story_Event_Graph.md"
        if story.is_file():
            events = _parse_story_events(_read_local_source(root, config, story))
        claims_file = data_dir / "resource_claims.json"
        if claims_file.is_file():
            raw = json.loads(_read_local_source(root, config, claims_file))
            for item in raw.get("claims", []) if isinstance(raw, dict) else []:
                if not isinstance(item, dict):
                    continue
                claims.append(dict(
                    id=str(item.get("id") or ""),
                    surface=str(item.get("surface") or ""),
                    resource=str(item.get("resource") or ""),
                    owner=str(item.get("owner") or ""),
                    label=str(item.get("label") or ""),
                    mode=str(item.get("mode") or ""),
                    start=str(item.get("start") or ""),
                    end=str(item.get("end") or ""),
                ))
        state_file = data_dir / "room_state.json"
        if state_file.is_file():
            raw = json.loads(_read_local_source(root, config, state_file))
            for item in raw.get("rooms", []) if isinstance(raw, dict) else []:
                if not isinstance(item, dict):
                    continue
                room_states.append(dict(
                    room=str(item.get("room") or ""),
                    mode=str(item.get("mode") or ""),
                    clearTags=[str(t) for t in (item.get("clear_tags") or [])],
                ))
        meta_file = data_dir / "dungeon_metadata.json"
        if meta_file.is_file():
            raw = json.loads(_read_local_source(root, config, meta_file))
            if isinstance(raw, dict):
                for key, value in sorted(raw.items()):
                    if not isinstance(value, dict):
                        continue
                    rooms_map = value.get("rooms")
                    dungeons.append(dict(
                        id=str(key),
                        name=str(value.get("name") or key),
                        entranceRoom=str(value.get("entrance_room") or ""),
                        expectedBlockset=value.get("expected_blockset") if type(value.get("expected_blockset")) is int else None,
                        expectedPalette=value.get("expected_palette") if type(value.get("expected_palette")) is int else None,
                        roomCount=len(rooms_map) if isinstance(rooms_map, dict) else 0,
                    ))
    payload = [locations, events, claims, room_states, dungeons]
    return dict(
        locations=locations, events=events, claims=claims,
        roomStates=room_states, dungeons=dungeons,
        planningRevision=digest(json.dumps(payload, sort_keys=True).encode()),
    )


def stage_dialogue_review(home, root, project, rom, config, version, area, draft):
    """Stage dialogue edits as a review packet without modifying ROM or source JSON."""
    import difflib
    if not isinstance(draft, dict) or draft.get("version") != version:
        raise Conflict()
    revision = draft.get("dialogueRevision")
    entries = draft.get("drafts")
    if (not isinstance(revision, str) or not re.fullmatch(r"[0-9a-f]{64}", revision)
            or not isinstance(entries, list) or not 1 <= len(entries) <= 64):
        raise Conflict()
    with tempfile.TemporaryDirectory(dir=home) as tmp:
        src = prepare_native(tmp, home, root, rom, config, None)
        current = dialogue_library(lambda *args: run_native(tmp, src, *args), Path(tmp), root, rom, config)
        if src.read_bytes() != rom:
            raise Conflict()
    if current["dialogueRevision"] != revision:
        raise Conflict()
    by_id = {m["id"]: m for m in current["messages"]}
    seen = set()
    normalized = []
    diff_lines = []
    for item in entries:
        if not isinstance(item, dict):
            raise Conflict()
        ident = item.get("id")
        bank = item.get("bank")
        before = item.get("before")
        after = item.get("after")
        if (type(ident) is not int or not 0 <= ident <= 65535 or ident in seen
                or not isinstance(bank, str) or not isinstance(before, str) or not isinstance(after, str)
                or before == after or len(after) > 4096):
            raise Conflict()
        existing = by_id.get(ident)
        if not existing or existing["text"] != before or existing["bank"] != bank:
            raise Conflict()
        seen.add(ident)
        normalized.append(dict(id=ident, bank=bank, before=before, after=after))
        diff_lines.extend(difflib.unified_diff(
            before.splitlines(), after.splitlines(),
            fromfile=f"${ident:03X} ({bank}) before",
            tofile=f"${ident:03X} ({bank}) proposed",
            lineterm="",
        ))
    normalized.sort(key=lambda row: row["id"])
    packet = dict(schema="yaze.ipad.dialogue_review.v1", version=version,
                  dialogueRevision=revision, area=area, drafts=normalized)
    data = json.dumps(packet, sort_keys=True).encode()
    receipt = digest(data)
    directory = home / "sync/dialogue-review" / receipt
    if (root / "project.yaze").read_bytes() != project or (root / "rom").read_bytes() != rom:
        raise Conflict()
    publish(directory / "diff.txt", ("\n".join(diff_lines) + "\n").encode("utf-8"))
    publish(directory / "review.json", data)
    if (directory / "review.json").read_bytes() != data:
        raise Conflict()
    return dict(area=area, version=version, receipt=receipt, staged=len(normalized))


def stage_editor_review(home, root, project, rom, config, version, area, draft):
    """Keep a review copy only. Rebind the exact saved source on this Mac."""
    key = draft["key"]
    kind = key["kind"]
    if kind not in ("room", "sheet") or key["version"] != version:
        raise Conflict()
    source = library_reply(home, root, project, rom, config, version, area, key)
    if any(source[k] != key[k] for k in ("kind", "id", "variant", "version")):
        raise Conflict()
    packet = dict(schema="yaze.ipad.editor_review.v1", key=key)
    if kind == "sheet":
        page, = source["art"]["pages"]
        backing, = source["art"]["sheets"]
        before = base64.b64decode(backing["indices"], validate=True)
        after = base64.b64decode(draft["pixels"], validate=True)
        fingerprint = digest(before)
        clearance = f'{version}/{page["window"]}/{key["id"]}/{fingerprint}'
        study = draft.get("study")
        limit = backing["limit"]
        if (len(before) != 4096 or len(after) != 4096 or limit not in (3, 7, 15)
                or max(after) > limit or before == after
                or page["sheet"] != key["id"] or page["backing"] != 0
                or study not in (None, "Scratch", "Variation A", "Variation B")
                or (study is None and (page["reserved"] is not False or page.get("clearance") != clearance
                                       or page["owner"] != "Shared sheet" or limit != 7))
                or not fingerprint == draft["fingerprint"] == source["sheetDigest"] == backing["fingerprint"]):
            raise Conflict()
        if study is not None:
            packet.update(schema="yaze.ipad.study_review.v1", study=study)
        packet.update(window=page["window"], fingerprint=fingerprint,
                      original=backing["indices"], pixels=draft["pixels"])
        image = Image.frombytes("L", (128, 64), before + after).point(lambda v: min(255, v * 255 // limit))
        preview = image_data(image.resize((768, 384), Image.Resampling.NEAREST))
    else:
        original, rows = draft["original"], draft["rows"]
        objects = source["objects"]
        if source.get("roomBinding") != 2 or len(original) != len(objects) or rows == original:
            raise Conflict()
        for group in (original, rows):
            last = -1
            for row in group:
                ident, index, obj, x, y, size = row
                if (any(type(n) is not int for n in row) or not last < ident < 2**62
                        or not 0 <= index < len(objects) or not 0 <= x < 64 or not 0 <= y < 64
                        or not -1 <= size < 16 or obj != objects[index]["id"]
                        or (ident < len(objects) and ident != index)):
                    raise Conflict()
                last = ident
        for i, obj in enumerate(objects):
            if original[i][:5] != [i, i, obj["id"], obj["x"], obj["y"]]:
                raise Conflict()
        packet.update(original=original, rows=rows)
        # A placement diagram, not a claim about collision or the compiled layout.
        from PIL import ImageDraw
        image = Image.open(io.BytesIO(base64.b64decode(source["image"]))).convert("RGB")
        draw = ImageDraw.Draw(image)
        for group, other, color in ((original, rows, "red"), (rows, original, "cyan")):
            for row in group:
                if row not in other:
                    x, y = row[3]*8, row[4]*8
                    draw.rectangle((x, y, x+7, y+7), outline=color, width=2)
        preview = image_data(image)
    data = json.dumps(packet, sort_keys=True).encode()
    receipt = digest(data)
    directory = home / "sync/editor-review" / receipt
    if (root / "project.yaze").read_bytes() != project or (root / "rom").read_bytes() != rom:
        raise Conflict()
    publish(directory / "preview.png", preview)
    publish(directory / "review.json", data)
    if (directory / "review.json").read_bytes() != data:
        raise Conflict()
    return dict(area=area, key=key, staged=1, receipt=receipt)


def library_reply(home, root, project, rom, config, version, area, request):
    if not isinstance(request, dict):
        raise ValueError()
    kind = request.get("kind")
    ident = request.get("id")
    variant = request.get("variant")
    if (type(ident) is not int or type(variant) is not int or not (
            (kind == "spriteArt" and 0x73 <= ident < 0xdf and -1 <= variant < 336*8) or
            (kind in ("catalog", "squares", "dialogue", "sprites", "planning") and ident == 0 and variant == 0) or
            (kind == "room" and 0 <= ident < 336 and -2 <= variant <= 255) or
            (kind == "sheet" and 0 <= ident < 255 and 0 <= variant < 5))):
        raise ValueError()
    if kind != "catalog" and request.get("version") != version:
        raise Conflict()
    cache = home / "sync/library" / f"{kind}-{ident}-{variant}.json"
    data = json.loads(cache.read_bytes()) if cache.is_file() else {}
    art = data.get("art") or {}
    refresh_room = kind == "room" and (variant == -2 or data.get("roomBinding") != 2 or (not data.get("unavailable") and (
        not art.get("finalWords") or "mechanics" not in data or not data.get("construction")
        or "shapeCheck" not in data or "systems" not in data or "routePackets" not in data or "entranceSource" not in data)))
    if kind == "planning":
        payload = planning_library(root, config)
        if (root / "project.yaze").read_bytes() != project or (root / "rom").read_bytes() != rom:
            raise Conflict()
        data = dict(version=version, kind=kind, id=ident, variant=variant, **payload)
        publish(cache, json.dumps(data).encode())
        return dict(data, area=area, staged=0)
    if (kind in ("sprites", "spriteArt", "dialogue") or data.get("version") != version
            or (kind in ("room", "sheet") and art.get("sheets"))
            or (kind == "sheet" and not data.get("sheetChecked")) or refresh_room):
        with tempfile.TemporaryDirectory(dir=home) as tmp:
            src = prepare_native(tmp, home, root, rom, config,
                                 project if kind == "room" and variant != -2 else None)
            if kind == "room" and variant == -2:
                sub = Path("compiler-source/Dungeons/Data/abyss_gbc")
                if config.get("code_folder") != "compiler-source" or not (root / sub).is_dir():
                    raise Conflict()
                dest = Path(tmp) / sub
                dest.mkdir(parents=True)
                for entry in (root / sub).iterdir():
                    if entry.suffix in (".txt", ".lz2", ".json") and entry.is_file():
                        if not entry.resolve().is_relative_to(root):
                            raise Conflict()
                        shutil.copyfile(entry, dest / entry.name)

            def inspect(*args):
                return run_native(tmp, src, *args)

            preview = (tablet_sprite_studio.preview_for_sheet(cache.parent, version, ident)
                       if kind == "spriteArt" and variant == -1 else None)
            payload = (dict(directory=tablet_sprite_studio.directory(root / "compiler-source", inspect)
                            if config.get("code_folder") == "compiler-source" else []) if kind == "sprites"
                       else tablet_sprite_studio.art(inspect, Path(tmp), ident, variant, preview) if kind == "spriteArt"
                       else dialogue_library(inspect, Path(tmp), root, rom, config) if kind == "dialogue"
                       else dungeon_squares(inspect, Path(tmp), project, rom) if kind == "squares"
                       else library_catalog(inspect, project) if kind == "catalog"
                       else library_preview(inspect, Path(tmp), kind, ident, variant))
            data = _library_packet(kind, ident, variant, payload, inspect,
                                   Path(tmp), project, rom, version)
            if src.read_bytes() != rom:
                raise Conflict()
        if (root / "project.yaze").read_bytes() != project or (root / "rom").read_bytes() != rom:
            raise Conflict()
        publish(cache, json.dumps(data).encode())
    return dict(data, area=area, staged=0)


def sync(home, area, message):
    if type(area) is not int or not 0 <= area < 192 or not isinstance(message, dict):
        raise ValueError()
    binding = json.loads((home / "world-link.json").read_bytes())
    root = Path(binding["path"]).resolve()
    project = (root / "project.yaze").read_bytes()
    config = dict(line.split("=", 1) for line in project.decode().splitlines() if "=" in line)
    saved_at = int((root / "rom").stat().st_mtime)
    rom = (root / "rom").read_bytes()
    if (config.get("project_id") != binding["project"] or config.get("rom_filename") != "rom"
            or config.get("expected_hash") != hashlib.sha1(rom).hexdigest()
            or config.get("role") != "dev"):
        raise Conflict()
    # This pairing is anchored to a known page. Never use a client-supplied path.
    original = json.loads((home / "Oracle" / f"{area}.json").read_bytes())
    if original["base"] != message["anchor"]:
        raise Conflict()
    version = digest(project + rom)
    if "desktop" in message:
        if set(message) != {"anchor", "desktop"}:
            raise Conflict()
        from studio_link import desktop
        return desktop(root, project, rom, version, area, message["desktop"], Conflict)
    if "spriteStudy" in message:
        if set(message) != {"anchor", "spriteStudy"} or config.get("code_folder") != "compiler-source":
            raise Conflict()
        try:
            review, image = tablet_sprite_studio.review_drawing(
                root / "compiler-source", version, message["spriteStudy"])
        except (KeyError, ValueError, TypeError) as exc:
            raise Conflict() from exc
        if (root / "project.yaze").read_bytes() != project or (root / "rom").read_bytes() != rom:
            raise Conflict()
        data = json.dumps(dict(review, area=area), sort_keys=True).encode()
        receipt = digest(data)
        folder = home / "sync/sprite-review" / receipt
        publish(folder / "editable.png", image_data(image))
        publish(folder / "review.json", data)
        return dict(area=area, version=version, digest=review["digest"], receipt=receipt, staged=1)
    if "editorReview" in message:
        return stage_editor_review(home, root, project, rom, config, version, area, message["editorReview"])
    if "dialogueReview" in message:
        if set(message) != {"anchor", "dialogueReview"}:
            raise Conflict()
        return stage_dialogue_review(home, root, project, rom, config, version, area, message["dialogueReview"])
    if "surfaceV1" in message:
        from tablet_surface_sync import route
        pack = json.loads(Path(__file__).with_name("surfaces.json").read_bytes())
        return route(root, project, rom, config, area, message, pack, Conflict)
    if "kitStudio" in message:
        from tablet_kit_studio import reply
        return reply(home, root, project, rom, config, version, area, message["kitStudio"],
                     prepare_native, run_native, Conflict)
    if "objectVariants" in message:
        import sys
        import tablet_object_variants
        return tablet_object_variants.route(sys.modules[__name__], home, root, project, rom,
                                            config, version, area, message["objectVariants"])
    if "palette" in message:
        import sys
        import tablet_palette
        return tablet_palette.route(sys.modules[__name__], home, root, project, rom,
                                    config, version, area, message["palette"])
    if "objectArt" in message:
        # Legacy submissions lack source identity, even if their pixels match.
        raise Conflict()
    if "objectArtV2" in message:
        return stage_object_art(home, root, project, rom, area, version, message["objectArtV2"], config)
    if "library" in message:
        reply = library_reply(home, root, project, rom, config, version, area, message["library"])
        if reply["kind"] == "room" and message.get("roomBinding") != 2:
            # Preserve browsing for older clients without exposing paintable cells.
            reply.pop("art", None)
            reply.pop("roomBinding", None)
        return reply
    if "spriteDraft" in message:
        return stage_sprite(home, root, project, rom, area, version, message["spriteDraft"], config)
    if "propertyDraft" in message:
        return stage_properties(home, root, project, rom, area, version, message["propertyDraft"], config)
    local = grid(message["tiles"])
    baseline = grid(message["baseTiles"])
    cache = home / "sync" / str(area)
    meta = cache / "page.json"
    old = json.loads(meta.read_bytes()) if meta.exists() else {}
    if old.get("version") == version and digest((cache / "sheet.png").read_bytes()) == old["art"]:
        remote, png = old["tiles"], (cache / "sheet.png").read_bytes()
    else:
        import check_tile16_pins as decoder
        remote, png = saved_page(home, root, area, rom, config, decoder)
        if (root / "project.yaze").read_bytes() != project or (root / "rom").read_bytes() != rom:
            raise Conflict()
        publish(cache / "sheet.png", png)
        publish(meta, json.dumps(dict(version=version, tiles=remote, art=digest(png))).encode())
    resolved = merge(baseline, local, remote)
    if local != baseline and message["art"] != digest(png):
        raise Conflict()
    edits = [dict(x=i%32, y=i//32, expected=b, proposed=v)
             for i, (b, v) in enumerate(zip(remote, resolved)) if b != v]
    context = None
    if message.get("areaContext") is True:
        import check_tile16_pins as decoder
        try:
            context = area_context(home, rom, decoder, area, version, project, root=root, config=config)
        except (Conflict, KeyError, ValueError, IndexError, OSError, subprocess.SubprocessError):
            # Metadata must never block terrain recovery.
            pass
    if (root / "project.yaze").read_bytes() != project or (root / "rom").read_bytes() != rom:
        raise Conflict()
    # Stage review packets in the private pairing directory only.
    active = cache / "review" / "terrain.json"
    if edits:
        key = digest(json.dumps([version, area, edits]).encode())[:24]
        packet = dict(schema="yaze.overworld_live_proposal.v1", id="ipad-" + key,
                      title="iPad overworld edits", author="Yaze iOS",
                      why="Review offline edits", map_id=area, cells=edits)
        data = json.dumps(packet).encode()
    else:
        data = None
    # Archive only this pairing's terrain packets, never other review types.
    if active.parent.exists():
        for path in active.parent.glob("*.json"):
            if path != active and not re.fullmatch(r"[0-9a-f]{24}", path.stem):
                continue
            previous = path.read_bytes()
            if path == active and previous == data:
                continue
            old = json.loads(previous)
            if (old.get("schema") != "yaze.overworld_live_proposal.v1" or old.get("map_id") != area
                    or old.get("author") != "Yaze iOS" or old.get("why") != "Review offline edits"):
                if path == active:
                    raise Conflict()
                continue
            publish(cache / "history" / (digest(previous) + ".json"), previous)
            if path != active or data is None:
                path.unlink()
    if data is not None and (not active.exists() or active.read_bytes() != data):
        publish(active, data)
    reply = dict(area=area, version=version, remote=remote, merged=resolved,
                 art=digest(png), staged=len(edits))
    if context is not None:
        reply["context"] = dict(context, savedAt=saved_at)
    if message["art"] != reply["art"]:
        reply["atlas"] = base64.b64encode(png).decode()
    if local != resolved or "atlas" in reply:
        reply["image"] = base64.b64encode(render(Image.open(io.BytesIO(png)), resolved)).decode()
    return reply
