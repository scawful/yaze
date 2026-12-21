"""Read-only Oracle sprite directory and literal draw-table previews."""

import base64
import hashlib
import io
import json
import re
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


def poses(text, rule):
    text = re.sub(r";[^\n]*", "", text)
    sheet, slot = None, -1
    if (
        rule.get("kind") == "static_sheet"
        and not rule.get("overrides")
        and not rule.get("alt_slot")
        and len(rule.get("allowed_sheets", [])) == 1
    ):
        candidate = number(rule["allowed_sheets"][0])
        if 0x73 <= candidate < 0xDF and number(rule["slot"]) in range(4):
            sheet, slot = candidate, number(rule["slot"])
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


def directory(code):
    if Path(code).is_symlink():
        raise ValueError("Unbound compiler source")
    code = Path(code).resolve()

    def portrait(rel):
        # This is an asset thumbnail, never an inferred pose or a playback frame.
        path = code / rel
        if (
            not rel.startswith("Data/graphics/npcs/")
            or not rel.endswith(".png")
            or ".." in Path(rel).parts
            or path.is_symlink()
            or not path.is_file()
            or not path.resolve().is_relative_to(code)
        ):
            return None
        try:
            with Image.open(path, formats=["PNG"]) as image:
                if image.width > 256 or image.height > 256 or image.mode != "P":
                    return None
                image.thumbnail((64, 64), Image.Resampling.NEAREST)
                png = io.BytesIO()
                image.convert("RGBA").save(png, format="PNG")
                return base64.b64encode(png.getvalue()).decode()
        except OSError:
            return None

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
        variants = {v["subtype"]: v["display_label"] for v in row.get("variants", [])}
        people = [
            n
            for n in npcs
            if number(n.get("sprite_id", roster.get("sprite_id"))) == ident
        ]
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
                    thumbnail=portrait(n.get("editable_png") or ""),
                    pose=None if n else pose,
                )
            )
    return rows


def art(inspect, work, sheet, variant):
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
        return dict(
            spriteArt=dict(
                indices=base64.b64encode(raw).decode(),
                digest=hashlib.sha256(raw).hexdigest(),
                colors=colors,
                half=half or "Index preview",
                project=bool(result.get("project_source")),
            )
        )
