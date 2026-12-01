"""Prepare wall source and compiled tables for one coordinated project Save.

The project supplies its own wall-profile generator. Run that generator against
a disposable data tree and return exact before/after bytes. The editor publishes
them alongside other pending project files under its ordinary transaction.
"""
import importlib.util
import json
import os
import runpy
from pathlib import Path
import shutil
import sys
import tempfile


def dump(doc):
    return json.dumps(doc, indent=1) + "\n"


def prepare(code, request):
    data = Path("Dungeons/Data")
    profiles = data / "wall_profiles"
    kits = data / "kits"
    config = profiles / "wall_profiles.json"
    room = request["room"]
    obj = f'{request["class"]:03X}'
    with tempfile.TemporaryDirectory(prefix="yaze-wall-source-") as tmp:
        stage = Path(tmp).resolve()
        shutil.copytree(code / data, stage / data, symlinks=True)
        # Run only the two text generators. Graphics pages and compression
        # streams are inputs to this edit.
        source = code / "Scripts/Generate/gen_wall_profiles.py"
        spec = importlib.util.spec_from_file_location("wall_gen", source)
        gen = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(gen)
        gen.REPO = code
        gen.DATA_DIR = stage / profiles
        gen.CONFIG = stage / config
        gen.KITS_DIR = stage / kits
        doc = json.loads(gen.CONFIG.read_bytes())
        groups = [g for g in doc["groups"] if not g.get("world") and
                  room in [int(r, 16) for r in g["rooms"]]]
        if len(groups) != 1:
            raise ValueError("Room has no unique primary profile")
        group = groups[0]
        by_name = {p["name"]: p for p in doc["profiles"]}
        profile = by_name[group["profile"]]
        if profile["name"] != request["profile"]:
            raise ValueError("Room profile changed since selecting the placement")
        words_path = profiles / profile["words"]
        if (stage / words_path).resolve().parent != gen.DATA_DIR:
            raise ValueError("Unexpected wall words source")
        words = json.loads((stage / words_path).read_bytes())
        original = [int(v.lstrip("$"), 16) for v in words["classes"][obj]]
        kit = json.loads((gen.KITS_DIR / (profile["kit"] + ".kit.json")).read_bytes())
        remap = {int(a, 16): int(b, 16) for a, b in (kit.get("char_map") or {}).items()}
        def effective(word):
            char = word & 0x3ff
            return (word & 0xfc00) | remap.get(char, char)
        if [effective(word) for word in original] != request["before"]:
            raise ValueError("Wall words changed since selecting the placement")
        new_words = request["after"]
        if len(new_words) != len(original) or any(not 0 <= w <= 65535 for w in new_words):
            raise ValueError("Invalid wall word span")
        changes = []
        def write(path, text):
            dest = stage / path
            if dest.is_symlink() or not dest.resolve().is_relative_to(stage):
                raise ValueError("Pattern target escaped the project")
            before = dest.read_text() if dest.exists() else None
            if before != text:
                changes.append(dict(path=str(path), before=before, after=text))
                dest.write_text(text)

        # Detect unrelated generator drift before proposing either derived file.
        derived = profiles / "wall_profiles.asm"
        if (stage / derived).read_text() != gen.render():
            raise ValueError("Existing wall_profiles.asm differs from its project generator")
        if request["local"]:
            # A light-world profile can share its parent's sync selector, which
            # keeps its loaded sheets, palette and door/stair dispatch intact.
            name = f'{profile["name"]}_room_{room:03x}'
            if name in by_name:
                raise ValueError("Room profile name already in use")
            if (kit.get("private_row") is not None or kit.get("palette") or
                    kit.get("share_row_kit") or kit.get("char_map") or not kit.get("sync_style")):
                raise ValueError("Local copy requires a sync-style kit with header-owned blockset and palette")
            old_kits = gen.render_kits()
            if old_kits != (gen.KITS_DIR/"kits.asm").read_text():
                raise ValueError("Existing kits.asm differs from its project generator")
            words_path = profiles / (name+".words.json")
            kit_path = kits / (name+".kit.json")
            if (stage / words_path).exists() or (stage / kit_path).exists():
                raise ValueError("A source file already uses the room copy name")
            write(kit_path, dump(dict(kit=name, profile=name, verdict="routed",
                         rooms=[f"{room:03X}"], sync_style=kit["sync_style"],
                         graphics_source_kit=kit.get("graphics_source_kit", kit["kit"]))))
            doc["profiles"].append(dict(id=len(doc["profiles"])+1,name=name,
                                       kit=name,words=words_path.name))
            group["rooms"]=[r for r in group["rooms"] if int(r,16)!=room]
            doc["groups"].append(dict(name=name,profile=name,rooms=[f"{room:03X}"]))
            write(config,dump(doc))
            words["profile"]=name
        # Preserve each raw source character when it still draws the desired
        # tile. For a changed tile, invert the same ten-bit map the game builds.
        encoded = []
        for old, desired in zip(original, new_words):
            char = desired & 0x3ff
            if effective(old) & 0x3ff == char:
                source_char = old & 0x3ff
            elif remap.get(char, char) == char:
                source_char = char
            else:
                source_char = next((src for src in sorted(remap) if remap[src] == char), None)
                if source_char is None:
                    raise ValueError(f"Character ${char:03X} is unavailable in this kit's character map")
            encoded.append(f"${(desired & 0xfc00) | source_char:04X}")
        words["classes"][obj] = encoded
        write(words_path,dump(words))
        write(derived,gen.render())
        if request["local"]:
            write(kits/"kits.asm",gen.render_kits())
            # Older Oracle projects reject duplicate sync IDs even for an
            # asset-free reference. Run the same kit gate as their normal Build
            # before publishing any part of a proposed room copy.
            checker = code / "Scripts/Build/check_vram_layout.py"
            if checker.is_file():
                check = runpy.run_path(str(checker)).get("check_kits_and_wall_profiles")
                if not callable(check):
                    raise ValueError("Cannot verify room-local graphics ownership with the project kit checker")
                # Some kits source their OOSG sheets outside Dungeons/Data.
                for definition in (stage / kits).glob("*.kit.json"):
                    for remap in json.loads(definition.read_bytes()).get("oosg_remaps", []):
                        relative = Path(remap["source"])
                        if relative.is_absolute() or ".." in relative.parts:
                            raise ValueError(f"Invalid kit graphics source {relative}")
                        dest = stage / relative
                        if not dest.exists():
                            dest.parent.mkdir(parents=True, exist_ok=True)
                            shutil.copyfile(code / relative, dest)
                violations = []
                check(stage, violations)
                if violations:
                    details = "\n".join(item["message"] for item in violations)
                    raise ValueError("The project kit checker rejected the room copy:\n" + details)
        return sorted(changes, key=lambda change: change["before"] is None)


if __name__ == "__main__":
    try:
        request = json.loads(Path(os.environ["YAZE_PATTERN_REQUEST"]).read_text())
        changes = prepare(Path.cwd(), request)
        Path(os.environ["YAZE_PATTERN_RESULT"]).write_text(json.dumps(changes))
    except (ValueError, KeyError, OSError, RuntimeError) as exc:
        sys.exit(str(exc))
