"""Read-only Oracle sprite directory and literal draw-table previews."""

import base64
import hashlib
import io
import json
import re
import subprocess
from pathlib import Path

from PIL import Image


def number(token):
    if type(token) is int:
        return token
    token = token.strip()
    if not re.fullmatch(r"-?(?:\$[0-9a-fA-F]+|%[01]+|0x[0-9a-fA-F]+|[0-9]+)", token):
        raise ValueError(token)
    return int(
        token.replace("$", "0x").replace("%", "0b"),
        0 if not token.lstrip("-").isdigit() else 10,
    )


def frames(body, sheet, slot):
    # Same seven literal tables and count-minus-one convention as ImportDrawTables.
    names = "start_index nbr_of_tiles x_offsets y_offsets chr properties sizes".split()
    data = {}
    active = None
    for line in body.splitlines():
        line = line.strip()
        if line == "}":
            break
        if not line:
            continue
        label = line.rstrip(":")
        if label.startswith(".") and label[1:] in names:
            active = label[1:]
            if active in data:
                return []
            data[active] = []
        elif active:
            command, values = line.split(None, 1)
            if command.lower() != ("dw" if active.endswith("offsets") else "db"):
                return []
            data[active].extend(number(v) for v in values.split(","))
    if set(data) != set(names):
        return []
    starts, counts, xs, ys, chars, props, sizes = [data[n] for n in names]
    if not 0 < len(starts) == len(counts) <= 256 or not 0 < len(chars) <= 128:
        return []
    if any(len(a) != len(chars) for a in (xs, ys, props, sizes)):
        return []
    if any(not 0 <= n <= 255 for n in starts + counts + chars + props) or set(sizes) - {
        0,
        2,
    }:
        return []
    result = []
    for start, count in zip(starts, counts):
        if start + count >= len(chars):
            return []
        cells = []
        for i in range(start, start + count + 1):
            x, y = (v - 65536 if v >= 32768 else v for v in (xs[i], ys[i]))
            if not (-128 <= x <= 127 and -112 <= y <= 143):
                return []
            p = props[i]
            side = 2 if sizes[i] else 1
            for dy in range(side):
                for dx in range(side):
                    u = side - 1 - dx if p & 64 else dx
                    v = side - 1 - dy if p & 128 else dy
                    tile = (
                        ((p & 1) << 8)
                        | ((chars[i] + 16 * v) & 240)
                        | ((chars[i] + u) & 15)
                    )
                    cells.append(
                        dict(
                            x=x + 8 * dx,
                            y=y + 8 * dy,
                            obj=tile,
                            flip=p >> 6,
                            row=p >> 1 & 7,
                            piece=i,
                            sheet=sheet if tile // 64 == 4 + slot else None,
                        )
                    )
        result.append(cells)
    return result


def sheet_choices(rule):
    """Offer the project's explicit source candidates, never a runtime guess."""
    if (rule.get("kind") != "static_sheet" or rule.get("overrides")
            or rule.get("alt_slot") is not None or not isinstance(rule.get("allowed_sheets"), list)):
        return None
    try:
        slot = number(rule["slot"])
        allowed = [number(n) for n in rule["allowed_sheets"]]
    except (KeyError, TypeError, ValueError, AttributeError):
        return None
    if (slot not in range(4) or not allowed or len(allowed) != len(set(allowed))
            or not all(0x73 <= n < 0xFF for n in allowed)):
        return None
    return dict(slot=slot, sheets=allowed)


def poses(text, rule):
    text = re.sub(r";[^\n]*", "", text)
    sheet, slot = None, -1
    choices = sheet_choices(rule)
    if choices and len(choices["sheets"]) == 1 and choices["sheets"][0] < 0xDF:
        sheet, slot = choices["sheets"][0], choices["slot"]
    scopes = re.split(r"(?m)^\s*([a-zA-Z_]\w*):\s*$", text)
    draws = []
    for label, body in zip(scopes[1::2], scopes[2::2]):
        if ".start_index" in body:
            draws.append((label, frames(body, sheet, slot)))
    if len(draws) != 1 or not draws[0][1]:
        return None
    label, table = draws[0]
    clips = []
    for match in re.finditer(r"%PlayAnimation\(([^()]+)\)", text, re.I):
        try:
            first, last, delay = map(number, match[1].split(","))
        except ValueError:
            continue
        if not (0 <= first <= last < len(table) and 0 <= delay <= 255):
            continue
        labels = re.findall(r"(?m)^[ \t]*(\.\w+:?|\w+:)[ \t]*$", text[: match.start()])
        state = labels[-1].rstrip(":") if labels else "Sequence"
        facing = re.search(r"(Down|Up|Left|Right|North|South|East|West)$", state)
        clips.append(
            dict(
                state=state,
                facing=facing[1] if facing else "Unknown",
                first=first,
                last=last,
                delay=delay,
            )
        )
    return dict(label=label, frames=table, clips=clips)


SWATCHES = bytes((i % 128) // 8 for i in range(128 * 8))


def read_portrait(code, rel):
    path = code / rel
    packed = rel.startswith(("Data/graphics/sprites/", "Data/graphics/editable/")) and rel.endswith("_editable.png")
    if (
        not (packed or rel.startswith("Data/graphics/npcs/") and rel.endswith(".png"))
        or ".." in Path(rel).parts or path.resolve() != path
        or path.is_symlink()
        or not path.is_file()
        or not path.resolve().is_relative_to(code)
    ):
        return None, None
    try:
        with Image.open(path, formats=["PNG"]) as image:
            if image.width > 256 or image.height > 256 or image.mode != "P":
                return None, None
            drawing = None
            if image.width == 128 and image.height in (40, 72, 104) and image.info.get("transparency") == 0:
                pixels = image.tobytes()
                palette = bytes((image.getpalette() or [])[:48])
                if (len(palette) == 48 and max(pixels) < 16
                        and pixels[-1024:] == SWATCHES):
                    pixels = pixels[:-1024]
                    drawing = dict(
                        indices=base64.b64encode(pixels).decode(),
                        colors=[int.from_bytes(palette[i:i+3], "big") for i in range(0, 48, 3)],
                        digest=hashlib.sha256(rel.encode() + b"\0" + pixels + palette).hexdigest(),
                    )
                    image = image.crop((0, 0, 128, image.height - 8))
            image.thumbnail((64, 64), Image.Resampling.NEAREST)
            png = io.BytesIO()
            image.convert("RGBA").save(png, format="PNG")
            return base64.b64encode(png.getvalue()).decode(), drawing
    except (OSError, ValueError):
        return None, None


def review_drawing(code, version, draft):
    """Rebind to a trusted roster entry. A client can send indices, never a path."""
    if (not isinstance(draft, dict)
            or set(draft) != {"sprite", "subtype", "version", "digest", "pixels", "study"}
            or draft["version"] != version
            or type(draft["sprite"]) is not int or type(draft["subtype"]) is not int
            or not 0 <= draft["sprite"] <= 255 or not -1 <= draft["subtype"] <= 255
            or draft["study"] not in ("Variation A", "Variation B", "Scratch")
            or not isinstance(draft["pixels"], str) or len(draft["pixels"]) not in (5464, 10924, 16384)):
        raise ValueError()
    pixels = base64.b64decode(draft["pixels"], validate=True)
    if len(pixels) not in (4096, 8192, 12288) or max(pixels) > 15:
        raise ValueError()
    # A generic sprite may have many unassigned catalog entries. Bind to
    # the server's path + palette + indices digest as well as the actor.
    candidates = [r for r in directory(code) if r["sprite"] == draft["sprite"]
                  and r["subtype"] == draft["subtype"] and r["drawing"]
                  and r["drawing"]["digest"] == draft["digest"]]
    if len({r["asset"] for r in candidates}) != 1:
        raise ValueError()
    row = candidates[0]
    source = row["drawing"]
    original = base64.b64decode(source["indices"])
    if len(pixels) != len(original) or pixels == original:
        raise ValueError()
    image = Image.frombytes("P", (128, len(pixels) // 128 + 8), pixels + SWATCHES)
    image.putpalette(b"".join(c.to_bytes(3, "big") for c in source["colors"]))
    image.info["transparency"] = 0
    names = sorted({r["name"] for r in candidates})
    return dict(schema="yaze.ios.sprite_art_review.v1", asset=row["asset"], name=" / ".join(names),
                colors=source["colors"], original=source["indices"], **draft), image


class PreviewPalettes:
    """Saved ROM swatches for the same unplaced preview used by desktop Yaze.

    Room-specific exports keep their room binding. Without a placement the
    roster may name a world. Otherwise use DefaultSpritePreviewPalettes.
    """

    def __init__(self, inspect):
        self.inspect = inspect
        self.groups = {}

    def group(self, name, index, count):
        key = name, index
        if key not in self.groups:
            self.groups[key] = None
            try:
                value = self.inspect("palette-get-colors", "--group=" + name,
                                     "--index=" + str(index))["Palette Colors"]
                if (value["group"] != name or value["palette_index"] != index
                        or value["color_count"] != count or len(value["colors"]) != count):
                    raise ValueError()
                colors = []
                for i, entry in enumerate(value["colors"]):
                    code = re.match(rf"^{i}: #([a-fA-F0-9]{{6}})(?: |$)", entry)
                    if not code:
                        raise ValueError()
                    colors.append(int(code[1], 16))
                self.groups[key] = colors
            except (OSError, ValueError, TypeError, KeyError, subprocess.SubprocessError):
                # Older helpers may lack a palette reader. Preserve index
                # inspection and never invent a room or substitute another row.
                pass
        return self.groups[key]

    def row(self, sheet, row, dark):
        # IsHighHalfSpriteSheet and OutdoorSpriteColors map 3bpp ink 1
        # to either column 1 or column 9. Ink zero is transparent in both.
        high = sheet - 0x73 in (0x52, 0x53, 0x5A, 0x5B, 0x5C, 0x5E, 0x5F)
        name = "Dark World" if dark else "Light World"
        if 1 <= row <= 4:
            table = self.group("global_sprites", int(dark), 60)
            start = (row - 1) * 15 + (8 if high else 0)
            colors = table and table[start:start + 7]
        elif row in (5, 6) and not high:
            name = "Preview"
            colors = self.group("sprites_aux3", row - 5, 7)
        elif row == 0 and not high:
            colors = self.group("sprites_aux1", 3 if dark else 1, 7)
        elif row in (0, 6):
            colors = self.group("sprites_aux2", (9 if dark else 7) - (row == 6), 7)
        elif row == 5:
            name = "Starting gear"
            sword, shield = self.group("swords", 0, 3), self.group("shields", 0, 4)
            colors = sword and shield and sword + shield
        elif row == 7:
            name = "Starting armor"
            table = self.group("armors", 0, 15)
            colors = table and (table[8:] if high else table[:7])
        else:
            return None
        if colors and len(colors) == 7:
            return dict(sheet=sheet, row=row, colors=[0] + colors,
                        source=f"{name} · OBJ {row} · " + ("high" if high else "low"))
        return None

    def attach(self, pose, people):
        worlds = {p.get("world_scope") for p in people if p.get("active", True)}
        cells = sorted({(c["sheet"], c["row"]) for frame in pose["frames"]
                        for c in frame if c["sheet"] is not None})
        rows = [self.row(sheet, row, worlds == {"DW"}) for sheet, row in cells]
        if rows and all(rows):
            pose["palettes"] = rows


def preview_for_sheet(folder, version, sheet):
    """A legacy viewer can use a single unambiguous palette from this roster."""
    file = folder / "sprites-0-0.json"
    if not file.is_file():
        return None
    result = None
    try:
        packet = json.loads(file.read_bytes())
        if (packet.get("version") != version or packet.get("kind") != "sprites"
                or packet.get("id") != 0 or packet.get("variant") != 0):
            return None
        for entry in packet["directory"]:
            pose = entry.get("pose") or {}
            used = {cell["row"] for frame in pose.get("frames", [])
                    for cell in frame if cell["sheet"] == sheet}
            if not used:
                continue
            candidates = [p for p in pose.get("palettes", []) if p["sheet"] == sheet]
            if len(candidates) != 1 or used != {candidates[0]["row"]}:
                return None
            palette = candidates[0]
            colors = palette["colors"]
            if (len(colors) != 8 or colors[0] != 0
                    or any(type(c) is not int or not 0 <= c <= 0xffffff for c in colors)
                    or not isinstance(palette["source"], str) or not palette["source"]
                    or (result and result != palette)):
                return None
            result = palette
    except (OSError, ValueError, TypeError, KeyError, AttributeError):
        # The directory is optional. Do not lose the indexed sheet when a
        # cached roster is incomplete or was written by an older version.
        return None
    return result


def directory(code, inspect=None):
    if Path(code).is_symlink():
        raise ValueError("Unbound compiler source")
    code = Path(code).resolve()

    portraits = {}
    palettes = PreviewPalettes(inspect) if inspect else None

    def portrait(rel):
        # A roster entry names a packed sheet. Never guess an animation or
        # infer an individual character's bounds from its pack.
        if rel not in portraits:
            portraits[rel] = read_portrait(code, rel)
        return portraits[rel]

    def read(rel):
        path = code / rel
        if (
            Path(rel).is_absolute()
            or ".." in Path(rel).parts
            or not path.is_file()
            or not path.resolve().is_relative_to(code)
            or path.is_symlink()
        ):
            return ""
        return path.read_text(encoding="utf-8", errors="replace")

    catalog = json.loads(read("Data/sprite_catalog.json") or "{}")
    rules = json.loads(read("Data/qa/sprite_requirements.json") or "{}")
    roster = json.loads(read("Data/npcs/npc_roster.json") or "{}")
    requirements = {}
    if rules.get("schema") == "oracle.sprite_requirements.v1":
        requirements = {number(r["id"]): r for r in rules["sprites"]}
    entries = {
        ident: dict(primary_name=r["name"])
        for ident, r in requirements.items()
        if r.get("name") and 0 <= ident <= 255
    }
    if catalog.get("format") == "oracle_sprite_catalog_v1":
        for key, row in catalog["sprites"].items():
            ident = number(row.get("id_dec", key))
            if 0 <= ident < 256:
                entries[ident] = row
    # Also support paired compiler snapshots with just the registry and ASM.
    symbols = dict(
        re.findall(
            r"(?m)^\s*(Sprite_\w+)\s*=\s*\$([\da-fA-F]+)\b",
            read("Sprites/sprite_registry_ids.asm"),
        )
    )
    for path in sorted((code / "Sprites").rglob("*.asm")):
        rel = path.relative_to(code).as_posix()
        if any(p.startswith(".") for p in Path(rel).parts):
            continue
        tokens = set(
            re.findall(
                r"(?m)^\s*!SPRID\s*=\s*(\$[\da-fA-F]+|Sprite_\w+)\s*$",
                re.sub(r";[^\n]*", "", read(rel)),
            )
        )
        if len(tokens) != 1:
            continue
        token = tokens.pop()
        value = token[1:] if token.startswith("$") else symbols.get(token)
        if value and int(value, 16) < 256:
            entry = entries.setdefault(int(value, 16), dict(primary_name=path.stem))
            paths = entry.setdefault("paths", [])
            if rel not in paths:
                paths.append(rel)
    npcs = (
        roster.get("npcs", []) if roster.get("format") == "oracle_npc_roster_v1" else []
    )
    for npc in npcs:
        entries.setdefault(number(npc.get("sprite_id", roster.get("sprite_id"))), {})
    rows = []
    for ident, row in sorted(entries.items()):
        paths = [
            p
            for p in row.get("paths", [])
            if p.startswith("Sprites/")
            and ".." not in Path(p).parts
            and p.endswith(".asm")
        ]
        pose = None
        if len(paths) == 1 and len(row.get("paths", [])) == 1:
            try:
                pose = poses(read(paths[0]), requirements.get(ident, {}))
            except (TypeError, ValueError, KeyError):
                pass
        # The catalog also contains descriptive entries with no numeric
        # subtype. Those already have the base row above the variants.
        variants = {v["subtype"]: v["display_label"] for v in row.get("variants", [])
                    if type(v.get("subtype")) is int and 0 <= v["subtype"] <= 255}
        people = [
            n
            for n in npcs
            if number(n.get("sprite_id", roster.get("sprite_id"))) == ident
        ]
        if palettes and pose:
            palettes.attach(pose, people)
        for n in people:
            variants.pop(n.get("subtype", -1), None)
        base = (
            row.get("yaze_label") or row.get("primary_name") or f"Sprite ${ident:02X}"
        )
        for n in (
            [{}] + people + [dict(subtype=k, label=v) for k, v in variants.items()]
        ):
            name = n.get("label") or n.get("npc_id") or base
            group = "NPCs" if n in people else row.get("group") or "Custom"
            tags = " ".join([group, name] + paths).lower()
            category = next(
                (
                    title
                    for word, title in [
                        ("follower", "Followers"),
                        ("boss", "Bosses"),
                        ("npc", "NPCs"),
                        ("enem", "Enemies"),
                        ("item", "Items"),
                    ]
                    if word in tags
                ),
                "Custom",
            )
            thumbnail, drawing = portrait(n.get("editable_png") or "")
            rows.append(
                dict(
                    sprite=ident,
                    subtype=n.get("subtype", -1),
                    name=name,
                    category=category,
                    group=group,
                    paths=paths,
                    asset=n.get("editable_png") or "",
                    messages=[number(m) for m in n.get("message_ids", [])],
                    thumbnail=thumbnail,
                    drawing=drawing,
                    pose=None if n else pose,
                    candidates=None if n else sheet_choices(requirements.get(ident, {})),
                )
            )
    return rows


def art(inspect, work, sheet, variant, preview=None):
    if not 0x73 <= sheet < 0xDF or not -1 <= variant < 336 * 8:
        raise ValueError()
    spec = "gray" if variant == -1 else f"room-sprite:0x{variant//8:X}:{variant%8}"
    path = work / "sprite.png"
    result = inspect(
        "gfx-export", f"--sheet=0x{sheet:X}", f"--palette={spec}", f"--png={path}"
    )
    half = result.get("palette_half", "")
    if (
        int(result["sheet"], 16) != sheet
        or result.get("world") is not None
        or (variant != -1 and half not in ("high (columns 8-15)", "low (columns 0-7)"))
    ):
        raise ValueError()
    with Image.open(path) as image:
        if image.mode != "P" or image.size != (128, 32) or image.getextrema()[1] > 7:
            raise ValueError()
        raw = image.tobytes()
        palette = image.getpalette()
        colors = [
            int.from_bytes(bytes(palette[i : i + 3]), "big") for i in range(0, 24, 3)
        ]
        if variant == -1 and preview and preview["sheet"] == sheet:
            colors = preview["colors"]
            half = preview["source"]
        return dict(
            spriteArt=dict(
                indices=base64.b64encode(raw).decode(),
                digest=hashlib.sha256(raw).hexdigest(),
                colors=colors,
                half=half or "Index preview",
                project=bool(result.get("project_source")),
            )
        )
