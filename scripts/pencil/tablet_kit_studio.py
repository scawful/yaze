"""Read-only kit gallery adapter. Only return derived pixels and named identities."""
import base64
from collections import defaultdict
import hashlib
import io
import json
from pathlib import Path
import re
import tempfile

from PIL import Image

FACES = ("North", "South", "West", "East")


def digest(data):
    return hashlib.sha256(data).hexdigest()


def unique(pairs):
    result = {}
    for key, value in pairs:
        if key in result:
            raise ValueError("duplicate key")
        result[key] = value
    return result


def read(path):
    return json.loads(path.read_bytes(), object_pairs_hook=unique)


def inside(root, name):
    if not name or Path(name).is_absolute() or ".." in Path(name).parts:
        raise ValueError("invalid source")
    path = (root / name).resolve()
    if not path.is_relative_to(root.resolve()):
        raise ValueError("outside project")
    return path


def encode(image):
    stream = io.BytesIO()
    image.save(stream, format="PNG")
    return base64.b64encode(stream.getvalue()).decode()


def poster(path):
    if path.suffix == ".txt":
        lines = [line.replace(".", "0") for line in path.read_text().splitlines() if line and not line.startswith("#")]
        if len(lines) != 32 or any(not re.fullmatch("[0-7]{128}", line) for line in lines):
            raise ValueError("invalid indexed source")
        image = Image.frombytes("L", (128, 32), bytes(int(x)*36 for x in "".join(lines)))
    else:
        with Image.open(path) as png:
            if png.width != 128 or png.height < 32 or png.height > 4096:
                raise ValueError("invalid gallery page")
            image = png.crop((0, 0, 128, 32)).convert("RGBA")
    return encode(image)


def door_source(code, kits, spec):
    binding = spec.get("door_frames")
    if not binding:
        return None, {}, []
    path = next((binding[key] for key in ("file", "json", "patterns_json") if binding.get(key)), None)
    doc = binding
    if path:
        file = inside(kits, path)
        if not file.is_file():
            file = inside(code, path)
        doc = read(file)
        # Distinct files with identical bytes have separate owners.
        identity = file.relative_to(code.resolve()).as_posix()
    else:
        identity = "inline:" + spec["kit"]
    names = {}
    for key, name in doc.get("native_patterns", {}).items():
        offset = int(key, 16)
        if offset in names or name not in doc.get("stamps", {}):
            raise ValueError("ambiguous door frame")
        names[offset] = name
    for key in doc.get("door_patterns", {}):
        offset = int(key, 16)
        names.setdefault(offset, f"Frame ${offset:04X}")
    return identity, names, [int(str(x),16) if isinstance(x,str) else x
                             for x in binding.get("native_grand_exit_rooms", [])]


def distinct(rows, field):
    result = {row[field]: row for row in rows}
    if len(result) != len(rows):
        raise ValueError("duplicate catalog identity")
    return result


def discover(code, native=None, manifest="Data/graphics/yaze_editable_manifest.json"):
    """Inventory even orphan kits. Native assignments alone authorize a preview."""
    kits = inside(code, "Dungeons/Data/kits")
    folder = inside(code, "Dungeons/Data/wall_profiles")
    source = read(folder / "wall_profiles.json") if (folder / "wall_profiles.json").is_file() else {}
    profiles = distinct(source.get("profiles", []), "name")
    assets_path = inside(code, manifest)
    assets = distinct([a for a in (read(assets_path)["assets"] if assets_path.is_file() else [])
                       if a.get("category") == "dungeon_kits" or "wall_kit" in a], "id")
    paths = {p.name[:-9]: inside(kits, p.name) for p in kits.glob("*.kit.json")}
    by_kit = defaultdict(list)
    for name, p in profiles.items():
        if p.get("kit"):
            by_kit[p["kit"]].append(name)
    resolved = distinct((native or {}).get("kits", []), "name")
    bound = distinct((native or {}).get("profiles", []), "name")
    names = sorted(paths.keys() | by_kit.keys() | resolved.keys())
    rows, frame_users, frame_sources = [], defaultdict(list), {}
    def entry(identity, title, profile="", owner=""):
        actual = bound.get(profile, {})
        return dict(id=identity, title=title, profile=profile, owner=owner, rooms=actual.get("rooms", []),
                    abyss=actual.get("abyss", []), frameUsers=[], frames={}, nativeGrand=[],
                    overrides=[], shared=[], warning="", image=None, available=True)

    for name in names:
        refs = by_kit.get(name, [])
        profile = refs[0] if len(refs) == 1 else ""
        row = entry("profile:"+profile if profile else "kit:"+name, name, profile)
        rows.append(row)
        try:
            spec = read(paths[name])
            if spec.get("kit") != name or len(refs) > 1:
                raise ValueError()
            owner = spec.get("graphics_source_kit", name)
            physical = read(paths[owner]) if owner != name else spec
            if (physical.get("kit") != owner or physical.get("graphics_source_kit")
                    or (owner != name and (not spec.get("sync_style")
                                           or physical.get("sync_style") != spec.get("sync_style")))):
                raise ValueError()
            row["owner"] = owner
            for field in ("share_row_kit", "share_palette_kit"):
                if field in physical:
                    link = physical[field]
                    borrowed = read(paths[link])
                    if link == owner or borrowed.get("kit") != link or borrowed.get(field):
                        raise ValueError()
                    row["shared"].append(field + " · " + link)
            for item in physical.get("room_sheets", []):
                room = int(item["room"],16)
                src = (kits / item["source"]).resolve()
                if not src.is_relative_to(code.resolve()) or not src.is_file():
                    raise FileNotFoundError()
                row["overrides"].append(room)
            if profile and not inside(folder, profiles[profile]["words"]).is_file():
                raise FileNotFoundError()
            identity, row["frames"], row["nativeGrand"] = door_source(code, kits, physical)
            if identity:
                frame_users[identity].append(name)
                frame_sources[name] = identity
            pages = sorted(physical.get("sheets", []), key=lambda s: s.get("slot") != 3)
            for page in pages:
                if page.get("source"):
                    src = inside(kits, page["source"])
                    if not src.is_file():
                        raise FileNotFoundError()
                    if not row["image"] and src.suffix == ".txt":
                        row["image"] = poster(src)
            if spec.get("blocked") or spec.get("verdict") == "partial":
                row.update(warning="Partial kit · unresolved art", available=False)
            if native and (resolved.get(name, {}).get("owner") != owner or
                           (profile and bound.get(profile, {}).get("kit") != name)):
                row.update(warning="Resolver ownership mismatch", available=False)
        except (ValueError, KeyError, TypeError, OSError):
            row.update(warning="Missing or ambiguous kit source", available=False)
    for row in rows:
        if row["title"] in frame_sources:
            row["frameUsers"] = sorted(frame_users[frame_sources[row["title"]]])
    for name, profile in profiles.items():
        if not profile.get("kit"):
            row = entry("profile:"+name, name, name, "Words only")
            if not inside(folder, profile["words"]).is_file() or (native and name not in bound):
                row.update(available=False, warning="Missing profile words")
            rows.append(row)
    for name, asset in assets.items():
        gallery = (native or {}).get("gallery", {})
        matched = gallery.get(name, "")
        row = entry("asset:"+name, asset.get("label", name), matched, owner="Gallery · "+name)
        if native and (name not in gallery or (matched and matched not in bound)):
            row.update(warning="Gallery binding unavailable", available=False)
        rows.append(row)
        try:
            row["image"] = poster(inside(code, asset["editable_png"]))
            for key in ("yaze_4bpp_bin","yaze_pal"):
                if not inside(code, asset[key]).is_file():
                    raise FileNotFoundError()
        except (KeyError, OSError, ValueError):
            row.update(warning="Missing gallery art or palette", available=False)
    distinct(rows, "id")
    return rows, dict(kits=len(names), profiles=len(profiles), assets=len(assets),
                      documents=len(frame_users), bindings=len(frame_sources))


def source_snapshot(code, target=None):
    state = hashlib.sha256()
    for sub in ("Dungeons/wall_profile_selector.asm", "Dungeons/abyss_gbc_interiors.asm",
                "Dungeons/Data/wall_profiles", "Dungeons/Data/kits", "Dungeons/Data/mc_kits",
                "Data/dungeons", "Data/graphics", "Config", "Util"):
        folder = inside(code, sub)
        for path in ([folder] if folder.is_file() else sorted(folder.rglob("*"))):
            if path.is_symlink():
                raise ValueError("redirected source")
            if not path.is_file() or path.name.startswith("."):
                continue
            rel = path.relative_to(code)
            data = path.read_bytes()
            state.update(rel.as_posix().encode() + b"\0" + hashlib.sha256(data).digest())
            if target is not None:
                dest = target / rel
                if dest.is_file():
                    if dest.read_bytes() != data:
                        raise ValueError("changed source")
                else:
                    dest.parent.mkdir(parents=True,exist_ok=True)
                    dest.write_bytes(data)
    return state.hexdigest()


def merged_doors(code, native):
    # Compiled bytes win. An overlay alone never creates a usable door type.
    types = distinct(native["doors"], "type")
    extra = inside(code, "Data/dungeons/expanded_doors.json")
    if extra.is_file():
        catalog = read(extra)
        seen = set()
        for item in catalog.get("doors", catalog.get("expanded_doors", [])):
            raw = next(item[k] for k in ("door_type","id","byte") if k in item)
            number = int(raw,16) if isinstance(raw,str) else raw
            if type(number) is not int or not 128 <= number <= 254 or number in seen:
                raise ValueError("duplicate or invalid door")
            seen.add(number)
            slug = item.get("slug", f"expanded_door.{number:02X}")
            if number in types:
                row = types[number]
                if row.get("slug") and row["slug"] != slug:
                    row.update(compiled=False, faces={}, name="Ambiguous · "+slug)
            else:
                types[number] = dict(type=number, name=item.get("display_name",slug), slug=slug,
                                     compiled=False, faces={}, custom=True, portal=False)
    return [types[i] for i in sorted(types)]


def door_selection(args, doors, room):
    index, kind = args.get("index"), args.get("type")
    if index is None and kind is None:
        return None
    if type(index) is not int or type(kind) is not int:
        raise ValueError()
    saved = distinct(room["doors"], "index")[index]
    face, position, original = saved["direction"], saved["position"], int(saved["type_id"],16)
    option = distinct(doors,"type")[kind]
    if (face not in FACES or face not in option["faces"] or option["compiled"] is not True
            or original in (20,22) or (original == 18 and face in ("North","South"))
            or sum(d["direction"] == face and d["position"] == position for d in room["doors"]) != 1):
        raise ValueError("unsupported or paired door")
    return [index,position,FACES.index(face),original,kind]


def reply(home, root, project, rom, config, version, area, args, prepare, run, conflict):
    key = args["room"]
    room, entrance = key["id"], key["variant"]
    if (key["kind"] != "room" or key["version"] != version or type(room) is not int or
            not 0 <= room < 336 or type(entrance) is not int or not 0 <= entrance <= 255):
        raise conflict()
    with tempfile.TemporaryDirectory(dir=home) as tmp:
        work = Path(tmp)
        src = prepare(tmp, home, root, rom, config)
        preview = dict(line.split("=",1) for line in (work/"page.yaze").read_text().splitlines() if "=" in line)
        code = inside(root,config["code_folder"])
        target = inside(work,preview["code_folder"])
        if not code.is_dir() or not target.is_dir() or not target.is_relative_to(work.resolve()):
            raise conflict()
        source_id = source_snapshot(code,target)
        manifest = config.get("custom_gfx_manifest") or "Data/graphics/yaze_editable_manifest.json"
        if manifest != (preview.get("custom_gfx_manifest") or "Data/graphics/yaze_editable_manifest.json"):
            raise conflict()
        room_flag = f"--room=0x{room:X}"
        def render(label, *flags):
            png = work/(label+".png")
            report = run(tmp,src,"dungeon-render",room_flag,f"--graphics-entrance=0x{entrance:X}",
                         f"--output={png}","--kit-inspect",*flags)
            if (int(report["room_id"],16) != room or int(report["graphics_entrance_id"],16) != entrance or
                    entrance not in [int(e["entrance_id"],16) for e in report["entrance_candidates"]]):
                raise conflict()
            with Image.open(png) as image:
                if image.format != "PNG" or image.size != (512,512):
                    raise conflict()
                return report, encode(image.convert("RGBA"))
        current, original = render("original")
        native = current["tablet_kit"]
        rows, stats = discover(target,native,manifest)
        doors = merged_doors(target,native)
        description = run(tmp,src,"dungeon-describe-room",room_flag,"--include-objects")
        if description["room_id"] != room:
            raise conflict()
        instances = [dict(index=d["index"], type=int(d["type_id"],16), position=d["position"],
                          face=d["direction"], x=d["tile_x"], y=d["tile_y"]) for d in description["doors"]]
        if native["compiled"]:
            for row in rows:
                if not row["id"].startswith("asset:"):
                    row.update(available=False,warning="Compiled WKPM takes precedence")
        catalog = digest(json.dumps([version,key,source_id,native,doors,instances,rows,original],
                                    sort_keys=True).encode())
        result = dict(room=key,revision=catalog,area=area,staged=0)
        if "choice" not in args:
            active = current.get("wall_kit_profile") or {}
            result.update(rows=rows, counts=stats, doors=doors, instances=instances, image=original,
                          current=current["wall_profile_source"], profile=active.get("profile_name",""),
                          kit=active.get("kit_name",""), offsets=native["offsets"], grand=native["grand"])
        else:
            if args.get("revision") != catalog:
                raise conflict()
            choice = args["choice"]
            selected = door_selection(args,doors,description)
            flags = []
            if choice != "current":
                item = distinct(rows,"id")[choice]
                if not item["available"]:
                    raise conflict()
                if choice.startswith("asset:"):
                    flags.append("--try-wall-kit="+choice[6:])
                else:
                    flags.append("--kit-candidate="+choice)
            if selected:
                flags.append("--kit-door="+json.dumps(selected,separators=(",",":")))
            if not flags:
                raise conflict()
            report, image = render("proposal",*flags)
            evidence = report["tablet_kit"]
            if evidence.get("door") != selected:
                raise conflict()
            warnings = []
            if choice.startswith("asset:"):
                gallery = report["try_wall_kit"]
                if gallery["asset_id"] != choice[6:] or not gallery["pages"] or gallery["rom_file_written"]:
                    raise conflict()
                if gallery.get("notes"):
                    warnings.append("Gallery page or palette mismatch. Inspect on Mac.")
                if not gallery["words_applied"]:
                    warnings.append("Room keeps its original wall words.")
            elif choice != "current" and evidence.get("candidate") != choice:
                raise conflict()
            if report.get("legacy_tile_patterns_override_detected"):
                warnings.append("Legacy tile patterns override parts of this kit.")
            if image == original:
                warnings.append("No visible change in this room.")
            result.update(choice=choice, door=selected, image=image, offsets=evidence["offsets"],
                          grand=evidence["grand"], warnings=warnings)
        if (src.read_bytes()!=rom or (root/"rom").read_bytes()!=rom or
                (root/"project.yaze").read_bytes()!=project or source_snapshot(code)!=source_id):
            raise conflict()
        return result
