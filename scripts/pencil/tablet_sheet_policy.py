"""Classify existing indexed art for local drafts. Never allocate or import."""
import base64
import hashlib
import json
import subprocess
from pathlib import Path

WINDOWS = {"global": "Global", "lw": "Light World", "dw": "Dark World",
           "special": "Special", "dungeon": "Dungeon", "minish": "Minish"}


def indexed_art(report, pixels, window, sheet):
    """Reuse the room backing contract for a single library sheet."""
    if len(pixels) != 4096 or max(pixels) > 15:
        return None
    limit = 15 if max(pixels) > 7 else 7
    colors = [round(i * 31 / limit) * 1057 if i <= limit else 0 for i in range(16)]
    page = dict(sheet=sheet, window=WINDOWS[window], slot=0, row=0, backing=0,
                colors=colors, image="", upper=[], reserved=True,
                owner="Project source" if report.get("project_source") else "Unverified")
    source = dict(indices=base64.b64encode(pixels).decode(), limit=limit,
                  fingerprint=hashlib.sha256(pixels).hexdigest())
    return dict(pages=[page], sheets=[source], palette=0, placements=[])


def planar_id(pixels):
    # Native inventory hashes 64 SNES 3bpp tiles, not the indexed PNG.
    planar = bytearray(1536)
    for i, value in enumerate(pixels):
        y, x = divmod(i, 128)
        tile = y // 8 * 16 + x // 8
        for bit, offset in enumerate((2*(y%8), 2*(y%8)+1, 16+y%8)):
            planar[tile*24 + offset] |= ((value >> bit) & 1) << (7 - x%8)
    return hashlib.sha1(planar).hexdigest()[:12]


def classify(report, rom_hash, window, sheet, source):
    if (report.get("rom_sha256") != rom_hash or report.get("window_world") != window
            or (window and report.get("window_present") is not True)):
        return "Unverified inventory"
    rows = [r for r in report["sheets"] if r["gfx"] == sheet]
    if len(rows) != 1:
        return "Ambiguous source"
    row = rows[0]
    if (row.get("hex") != f"0x{sheet:02X}" or type(row["gfx"]) is not int
            or not isinstance(report["rules"]["reserved"], dict)):
        return "Unverified inventory"
    if (row["hex"] in report["rules"]["reserved"]
            or any(k in row for k in ("reserved", "reserved_blocks", "flagged", "engine_loaded"))):
        return "Reserved or owner approval required"
    if ("error" in row or row.get("kind") != "3bpp-lz2" or row.get("shares_pointer_with") != []
            or row.get("all_empty") is not False or row.get("unreferenced") is not False
            or type(row.get("stored_bytes")) is not int or row["stored_bytes"] <= 0):
        return "Shared pointer or unsupported storage"
    pixels = base64.b64decode(source["indices"], validate=True)
    if (len(pixels) != 4096 or source["limit"] != 7 or max(pixels) > 7
            or hashlib.sha256(pixels).hexdigest() != source["fingerprint"]
            or planar_id(pixels) != row.get("sha1")):
        return "Different backing pixels"
    return "Shared sheet"


def source_owners(work, preview):
    owners = set()
    if not preview.get("source_spec_sha1") and not preview.get("source_spec"):
        return owners
    path = (work / preview["source_spec"]).resolve()
    if not path.is_relative_to(work.resolve()):
        raise ValueError()
    data = path.read_bytes()
    if hashlib.sha1(data).hexdigest() != preview["source_spec_sha1"]:
        raise ValueError()
    spec = json.loads(data)
    if spec["schema_version"] != 2 or not spec["sheets"]:
        raise ValueError()
    for entry in spec["sheets"]:
        global_id = "global_sheet" in entry
        value = entry["global_sheet" if global_id else "sprite_sheet"]
        if isinstance(value, str):
            value = int(value.replace("$", "0x"), 0)
        if type(value) is not int or not (223 <= value <= 254 if global_id else 12 <= value <= 102):
            raise ValueError()
        worlds = entry.get("worlds", list(range(5)))
        if not worlds or any(type(i) is not int or not 0 <= i <= 4 for i in worlds):
            raise ValueError()
        # Inactive flag variants are also owner-controlled. Never infer free slots.
        for i in worlds:
            owners.add((value, list(WINDOWS.values())[i+1]) if global_id else (value+115, "Global"))
    return owners


def kit_owners(code, configured):
    path = (code / (configured or "Data/graphics/yaze_editable_manifest.json")).resolve()
    if not path.is_relative_to(code.resolve()):
        raise ValueError()
    if not configured and not path.exists():
        return set()
    manifest = json.loads(path.read_bytes())
    if manifest["schema_version"] not in (1, 2) or not isinstance(manifest["assets"], list):
        raise ValueError()
    owners = set()
    for asset in manifest["assets"]:
        if "wall_kit" not in asset:
            continue
        for page in asset["wall_kit"]["pages"]:
            if page.get("provider") != "oosg":
                continue
            sheet = page["global_sheet"]
            if not page["owner"] or type(sheet) is not int or not 0 <= sheet < 255:
                raise ValueError()
            # A kit declaration alone does not delimit its active worlds.
            owners.update((sheet, name) for name in WINDOWS.values())
    return owners


def checked_context(work, project):
    # The paired preview project can have different paths. Never silently
    # accept missing ownership settings or a missing manifest.
    def fields(text):
        result = {}
        for line in text.splitlines():
            name, sep, value = line.partition("=")
            if sep and name.strip() in ("reserved_sheets", "reserved_blocks", "flagged_sheets",
                                        "source_spec_sha1", "write_policy", "hack_manifest_file",
                                        "custom_gfx_manifest", "source_spec", "code_folder"):
                if name.strip() in result:
                    raise ValueError()
                result[name.strip()] = value.strip()
        return result
    live = fields(project.decode())
    preview = fields((work / "page.yaze").read_text())
    if live.get("write_policy", "warn") not in ("allow", "warn"):
        return False
    for key in ("reserved_sheets", "reserved_blocks", "flagged_sheets", "source_spec_sha1"):
        if live.get(key, "") != preview.get(key, ""):
            return False
    if live.get("custom_gfx_manifest","") != preview.get("custom_gfx_manifest",""):
        return False
    manifest = live.get("hack_manifest_file")
    if not manifest or preview.get("hack_manifest_file") != manifest:
        return False
    path = (work / manifest).resolve()
    if not path.is_relative_to(work.resolve()) or not path.is_file():
        return False
    regions = json.loads(path.read_bytes()).get("graphics_sheet_regions")
    if not isinstance(regions, dict) or not regions:
        return False
    if bool(live.get("source_spec")) != bool(preview.get("source_spec")):
        return False
    code = (work / preview.get("code_folder", "")).resolve()
    if not code.is_relative_to(work.resolve()) or not code.is_dir():
        return False
    return source_owners(code, preview) | kit_owners(code, preview.get("custom_gfx_manifest"))


def annotate(art, inspect, work, project, rom, version):
    if not art or not art.get("sheets"):
        return
    pages = art["pages"]
    for page in pages:
        page["reserved"] = True
        page.pop("clearance", None)
        if page.get("owner") != "Project source":
            page["owner"] = "Unverified"
    try:
        owners = checked_context(Path(work), project)
        if version != hashlib.sha256(project + rom).hexdigest() or owners is False:
            return
    except (OSError, ValueError, AttributeError, KeyError, TypeError):
        return
    reports = {}
    rom_hash = hashlib.sha256(rom).hexdigest()
    for page in pages:
        try:
            name, number = page["window"], page["sheet"]
            if page["owner"] == "Project source" or name == "Room override" or (number, name) in owners:
                page["owner"] = "Project source"
                continue
            if type(number) is not int or not 0 <= number < 255:
                continue
            window = next((k for k, v in WINDOWS.items() if v == name), None)
            if not window or (window != "global") != (0xDF <= number <= 0xFE):
                continue
            window = None if window == "global" else window
            backing = page["backing"]
            if type(backing) is not int or not 0 <= backing < len(art["sheets"]):
                continue
            source = art["sheets"][backing]
            if any(((p["sheet"], p["window"]) == (number, name) and
                    art["sheets"][p["backing"]] != source) or
                   (p["backing"] == backing and (p["sheet"], p["window"]) != (number, name))
                   for p in pages):
                page["owner"] = "Ambiguous source"
                continue
            if window not in reports:
                reports[window] = {}
                flags = [f"--world={window}"] if window else []
                reports[window] = inspect("gfx-sheet-inventory", *flags)
            owner = classify(reports[window], rom_hash, window, number, source)
            page["owner"] = owner
            if owner == "Shared sheet":
                page["clearance"] = f'{version}/{name}/{number}/{source["fingerprint"]}'
                page["reserved"] = False
        except (ValueError, KeyError, IndexError, TypeError, AttributeError, OSError, subprocess.SubprocessError):
            continue
