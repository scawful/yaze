"""Import iPad surface transfers into a new Mac Dev project copy only."""

import argparse
import base64
import hashlib
import json
from pathlib import Path
import re
import shutil
import struct
import sys
import tempfile
import zlib

from tablet_surface_pack import decode

HEAD = 0x2EE000
LIMIT = HEAD + 0x7C0
RECORD = 24 + 3072


def require(ok, reason):
    if not ok:
        raise ValueError(reason)


def compress(data):
    """Shortest overworld LC-LZ2 encoding using literals, fills and copies."""
    best = [b""] * (len(data) + 1)
    for i in reversed(range(len(data))):
        options = []
        run = copy = True
        for n in range(1, len(data) - i + 1):
            block = data[i : i + n]
            prefix = bytes([n - 1]) if n <= 32 else bytes([224, n - 1])

            def offer(cmd, body):
                tag = cmd << (5 if n <= 32 else 2)
                options.append(
                    bytes([prefix[0] | tag]) + prefix[1:] + body + best[i + n]
                )

            offer(0, block)
            run = run and block[-1] == block[0]
            if run:
                offer(1, block[:1])
            if copy and n >= 3:
                pos = data.find(block, 0, i)
                copy = pos >= 0
                if copy:
                    offer(4, pos.to_bytes(2, "big"))
        best[i] = min(options, key=len)
    return best[0] + b"\xff"


def unused_quads(rom, dec, dictionary):
    """Reserve every reference before taking a blank expanded entry."""
    count, tables = dec._native_table_addresses(rom)
    require(
        count == 192 and rom[dec.MAP32_EXP_FLAG_PC] != 4, "Unsupported Map32 dictionary"
    )
    used = {0, dictionary.index((0, 0, 0, 0))}

    def reserve(high, low, index):
        parts = []
        for table in (high, low):
            pointer = dec.read_u24(rom, table + index * 3)
            require(pointer != 0, "Unbound map stream")
            data = dec.lz2_decompress_ow(rom, dec.snes_to_pc(pointer), max_output=256)
            require(len(data) == 256, "Short map stream")
            parts.append(data)
        used.update(hi * 256 + lo for hi, lo in zip(*parts))

    for area in range(count):
        if area < 160:
            if rom[0x1423FF] == 0xEA:
                reserve(0x142400, 0x142640, area)
            else:
                reserve(dec.MAP32_PTR_HI_PC, dec.MAP32_PTR_LO_PC, area)
        else:
            reserve(tables["map32_high"], tables["map32_low"], area)
    for slot in range(16):
        if rom[HEAD + 135 + 8 * slot] & 1:
            reserve(HEAD + 32, HEAD + 80, slot)
    return iter(
        i for i, quad in enumerate(dictionary) if i not in used and quad == (0, 0, 0, 0)
    )


def write_blank(out, dec, slot, quad):
    group, offset = divmod(slot, 4)
    for table, tile in zip(dec.MAP32_EXPANDED_PCS, quad):
        base = table + group * 6
        out[base + offset] = tile & 255
        high = base + 4 + offset // 2
        shift = 4 if offset % 2 == 0 else 0
        require(out[high] & (15 << shift) == 0, "Expected blank Map32")
        out[high] |= (tile >> 8) << shift


def overlays(rom, dec, changes):
    pages = [(tuple(ids), tiles) for ids, tiles in decode(rom, dec)]
    require(set(changes) <= {ids for ids, _ in pages}, "Overlay aliases changed")
    out = bytearray(rom)
    cursor = HEAD + 256
    locations = {}
    dictionary = dec.decode_map32_table(rom)
    reverse = {t: i for i, t in reversed(list(enumerate(dictionary)))}
    available = None
    expected = {}
    pairs = set()
    for ids, old in pages:
        tiles = changes.get(ids, old)
        expected[ids] = tiles
        streams = []
        for base in (HEAD + 32, HEAD + 80):
            pos = dec.snes_to_pc(dec.read_u24(rom, base + 3 * (ids[0] - 144)))
            require(HEAD + 256 <= pos < LIMIT, "Unrecognized stream layout")
            streams.append(bytearray(dec.lz2_decompress_ow(rom, pos, max_output=256)))
        for k in range(256):
            i = (k // 16) * 64 + 2 * (k % 16)
            quad = tuple(tiles[j] for j in (i, i + 1, i + 32, i + 33))
            if dictionary[streams[0][k] * 256 + streams[1][k]] != quad:
                if quad not in reverse:
                    if available is None:
                        available = unused_quads(rom, dec, dictionary)
                    slot = next(available, None)
                    require(slot is not None, "No unused blank Map32 entries")
                    write_blank(out, dec, slot, quad)
                    reverse[quad] = slot
                streams[0][k], streams[1][k] = divmod(reverse[quad], 256)
        # Distinct layouts must not become aliases after painting identical tiles.
        pair = tuple(map(bytes, streams))
        duplicate = pair in pairs
        pairs.add(pair)
        for base, raw in zip((HEAD + 32, HEAD + 80), streams):
            key = bytes(raw)
            if duplicate and base == HEAD + 80:
                key = (key, ids)
            if key not in locations:
                encoded = compress(bytes(raw))
                require(cursor + len(encoded) <= LIMIT, "Overlay bank full")
                locations[key] = (0x5DE000 + cursor - HEAD).to_bytes(3, "little")
                out[cursor : cursor + len(encoded)] = encoded
                cursor += len(encoded)
            for source in ids:
                p = base + 3 * (source - 144)
                out[p : p + 3] = locations[key]
    require(
        {tuple(ids): t for ids, t in decode(bytes(out), dec)} == expected,
        "Repacked overlays changed alias groups or tiles",
    )
    return finalize_dictionary(rom, out, dec, dictionary, available is not None)


def finalize_dictionary(rom, out, dec, dictionary, changed):
    if changed:
        # The native directory records a checksum for each expanded quadrant.
        # Retain its record order and all unrelated fields.
        start = dec.lnl.DIRECTORY_PC
        size = dec.lnl.DIRECTORY_SIZE
        directory = out[start : start + size]
        count = struct.unpack_from("<H", directory, 18)[0]
        for offset in range(32, 32 + 16 * count, 16):
            key, _, addr, rows, width, _ = struct.unpack_from(
                "<HHIHHI", directory, offset
            )
            if 401 <= key <= 404:
                base = dec.snes_to_pc(addr)
                require(
                    base == dec.MAP32_EXPANDED_PCS[key - 401],
                    "Unexpected quadrant address",
                )
                struct.pack_into(
                    "<I",
                    directory,
                    offset + 12,
                    zlib.crc32(out[base : base + rows * width]),
                )
        directory[28:32] = bytes(4)
        struct.pack_into("<I", directory, 28, zlib.crc32(directory))
        out[start : start + size] = directory
    result = bytes(out)
    count, tables = dec._native_table_addresses(result)
    updated = dec.decode_map32_table(result)
    for area in range(count):
        require(
            dec.decode_map16_grid(rom, area, dictionary, tables)
            == dec.decode_map16_grid(result, area, updated, tables),
            "Ordinary map changed",
        )
    return result


def minish(project, changes):
    rows = {}
    match = re.search(rb"(?m)^minish_terrain=([^\r\n]*)", project)
    if match:
        original = match[1].decode()
        require(
            re.fullmatch("M1([0-9A-F][01][0-9A-F]{3094})+", original),
            "Unknown Minish format",
        )
        for i in range(2, len(original), RECORD):
            slot = int(original[i], 16)
            require(slot not in rows, "Duplicate Minish page")
            rows[slot] = original[i : i + RECORD]
    for source, tiles in changes.items():
        slot = source - 192
        require(
            0 <= slot < 16 and slot not in rows,
            "Minish page already authored or invalid",
        )
        rows[slot] = f"{slot:X}03A3B3CFF534DFF5B00025B" + "".join(
            f"{x:03X}" for x in tiles
        )
    line = b"minish_terrain=M1" + "".join(rows[k] for k in sorted(rows)).encode()
    if match:
        return project[: match.start()] + line + project[match.end() :]
    require(project.count(b"[project]\n") == 1, "Expected native project")
    return project.replace(b"[project]\n", b"[project]\n" + line + b"\n")


def paired_files(root, pack):
    version = pack["version"]
    require(re.fullmatch("[0-9a-f]{64}", version), "Bad snapshot ID")
    directory = root / "project" / "iPad-Surfaces" / version
    require(directory.resolve() == directory, "Redirected surface directory")
    files = sorted(directory.glob("[0-9A-F][0-9A-F].json"))
    require(
        files and all(path.is_file() and not path.is_symlink() for path in files),
        "No paired drafts here yet. Use Save to Mac on iPad first.",
    )
    return files


def prepare(root, pack, files, dec, paired=False):
    project = (root / "project.yaze").read_bytes()
    rom = (root / "rom").read_bytes()
    digest = hashlib.sha256(project + rom).hexdigest()
    native_slots = set()
    if paired and digest != pack["version"]:
        directory = files[0].parent
        require(
            any(
                (directory / name).is_file()
                and (directory / name).read_text()
                == hashlib.sha256(project).hexdigest()
                for name in ("descriptor", "descriptor-next")
            ),
            "Another editor changed the project",
        )
        match = re.search(rb"(?m)^minish_terrain=M1([0-9A-F]+)\n", project)
        require(match and len(match[1]) % RECORD == 0, "Unknown saved Minish data")
        native_slots = {
            192 + int(match[1][i : i + 1], 16) for i in range(0, len(match[1]), RECORD)
        }
        project = project[: match.start()] + project[match.end() :]
        digest = hashlib.sha256(project + rom).hexdigest()
    old = b"expected_hash=" + hashlib.sha1(rom).hexdigest().encode()
    require(
        pack["version"] == digest
        and old in project.splitlines()
        and b"role=dev" in project.splitlines()
        and b"rom_filename=rom" in project.splitlines(),
        "Project changed. Refresh the snapshot before importing.",
    )
    require(dec._native_table_addresses(rom)[0] == 192, "Unexpected map count")
    pages = {p["source"]: p for p in pack["overlays"]}
    bg, small = {}, {}
    for file in files:
        require(file.stat().st_size <= 32768, "Oversized surface")
        doc = json.loads(file.read_bytes())
        anchor, version, kind, src, art = doc["identity"].split("-")
        source = int(src)
        tiles = doc["tiles"]
        if paired:
            require(file.name == f"{source:02X}.json", "Wrong paired surface")
        require(
            anchor == pack["anchor"]
            and version == digest
            and type(doc["host"]) is int
            and 0 <= doc["host"] < 192
            and isinstance(tiles, list)
            and len(tiles) == 1024
            and all(type(t) is int and 0 <= t < 4096 for t in tiles),
            "Invalid transfer",
        )
        if kind == "Minish":
            require(
                192 <= source <= 207
                and doc["aliases"] == [source]
                and source not in small
                and b"OOSM" not in rom,
                "Invalid Minish slot",
            )
            atlas = pack["minishPreview"]
            small[source] = tiles
        else:
            require(kind == "Overlays" and source in pages, "Invalid background")
            page = pages[source]
            ids = tuple(page["aliases"])
            require(doc["aliases"] == list(ids) and ids not in bg, "Alias mismatch")
            atlas = page["atlas"]
            bg[ids] = tiles
        require(
            hashlib.sha256(base64.b64decode(atlas)).hexdigest() == art, "Wrong atlas"
        )
    require(native_slots <= small.keys(), "Missing previously saved Minish draft")
    if small:
        print(
            "Project-only Minish pages", ", ".join(f"${x:02X}" for x in sorted(small))
        )
        project = minish(project, small)
    if bg:
        rom = overlays(rom, dec, bg)
        project = project.replace(
            old, b"expected_hash=" + hashlib.sha1(rom).hexdigest().encode(), 1
        )
    return project, rom


def fingerprints(rom, dec):
    result = {}
    for aliases, tiles in decode(rom, dec):
        digest = hashlib.sha256()
        for y in range(0, 32, 2):
            for x in range(0, 32, 2):
                i = y * 32 + x
                digest.update(
                    struct.pack(
                        "<4H", tiles[i], tiles[i + 1], tiles[i + 32], tiles[i + 33]
                    )
                )
        for source in aliases:
            result[f"{source:02X}"] = digest.hexdigest()
    return result


def reviewed_layouts(root, rom, dec, approvals, review=False):
    before = fingerprints((root / "rom").read_bytes(), dec)
    after = fingerprints(rom, dec)
    reference = json.loads(
        (root / "compiler-source/Config/oosv_layouts.json").read_bytes()
    )
    require(
        before == reference and before.keys() == after.keys(),
        "Review existing terrain drift first",
    )
    changes = {key + "=" + after[key] for key in before if before[key] != after[key]}
    if review:
        require(not approvals, "Use either interactive or explicit review")
        original = {
            tuple(ids): tiles for ids, tiles in decode((root / "rom").read_bytes(), dec)
        }
        for ids, tiles in decode(rom, dec):
            old = original[tuple(ids)]
            delta = [i for i, tile in enumerate(tiles) if tile != old[i]]
            if not delta:
                continue
            print(
                "Background",
                " / ".join(f"${x:02X}" for x in ids),
                "·",
                len(delta),
                "changed tiles",
            )
            for i in delta[:12]:
                print(f"  ({i % 32},{i // 32})  ${old[i]:03X} → ${tiles[i]:03X}")
            if len(delta) > 12:
                print("  … and", len(delta) - 12, "more")
        if changes:
            require(
                input("Approve these layouts in the new copy only? [y/N] ")
                .strip()
                .lower()
                == "y",
                "Cancelled. No project created.",
            )
            approvals = changes
    require(
        set(approvals) == changes,
        "Review changes before building the copy. Exact approvals: "
        + " ".join("--approve-layout " + item for item in sorted(changes)),
    )
    return after


def desktop(root, dec):
    """Apply native desktop layout drafts to a test copy, retaining saved M1."""
    project = (root / "project.yaze").read_bytes()
    rom = (root / "rom").read_bytes()
    old = b"expected_hash=" + hashlib.sha1(rom).hexdigest().encode()
    lines = project.splitlines()
    require(
        lines.count(old) == 1 and b"role=dev" in lines and b"rom_filename=rom" in lines,
        "Expected matching Dev ROM",
    )
    fields = [line for line in lines if line.startswith(b"overlay_terrain=")]
    if not fields:
        return project, rom
    value = fields[0].split(b"=", 1)[1]
    require(
        len(fields) == 1 and re.fullmatch(rb"B1([0-9A-F]{6148}){1,16}", value),
        "Invalid desktop BG draft",
    )
    pages = {tuple(ids): tiles for ids, tiles in decode(rom, dec)}
    changes = {}
    for off in range(2, len(value), 6148):
        mask = int(value[off : off + 4], 16)
        ids = tuple(144 + i for i in range(16) if mask & (1 << i))
        tiles = [int(value[i : i + 3], 16) for i in range(off + 4, off + 6148, 3)]
        require(
            ids not in changes and pages.get(ids) == tiles[:1024],
            "BG aliases or source tiles changed",
        )
        changes[ids] = tiles[1024:]
    result = overlays(rom, dec, changes)
    project = re.sub(rb"(?m)^overlay_terrain=[^\r\n]*\r?\n?", b"", project)
    return (
        project.replace(
            old, b"expected_hash=" + hashlib.sha1(result).hexdigest().encode(), 1
        ),
        result,
    )


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--desktop", action="store_true", help="Use saved desktop BG and M1 pages"
    )
    parser.add_argument("--pack", type=Path)
    for name in ("project", "decoder", "output"):
        parser.add_argument("--" + name, type=Path, required=True)
    parser.add_argument(
        "--review",
        action="store_true",
        help="Review the background changes interactively",
    )
    parser.add_argument(
        "--approve-layout",
        action="append",
        default=[],
        metavar="ID=SHA256",
        help="Approve one reviewed layout in the new copy only",
    )
    parser.add_argument(
        "--paired", action="store_true", help="Read the paired drafts from the project"
    )
    parser.add_argument(
        "--nest-module",
        type=Path,
        help="Oracle checkout holding the pinned test module",
    )
    parser.add_argument(
        "--blank-nest",
        action="store_true",
        help="Seed an empty walkable C0 in a new review copy",
    )
    parser.add_argument("files", type=Path, nargs="*")
    args = parser.parse_args()
    sys.path.insert(1, str(args.decoder.resolve()))
    import check_tile16_pins as dec

    root, dest = args.project.resolve(), args.output.absolute()
    require(
        dest.suffix == ".yazeproj"
        and not dest.exists()
        and root not in dest.resolve().parents,
        "Choose a new separate .yazeproj",
    )
    require(args.desktop or args.pack, "Choose a surface pack or --desktop")
    pack = {} if args.desktop else json.loads(args.pack.read_bytes())
    require(
        sum((bool(args.files), args.paired, args.blank_nest, args.desktop)) == 1,
        "Choose paired drafts, export files or the blank nest",
    )
    require(
        not args.blank_nest or args.nest_module, "Blank nest requires the test module"
    )
    files = paired_files(root, pack) if args.paired else args.files
    snapshot = {path: path.read_bytes() for path in files}
    initial = hashlib.sha256(
        (root / "project.yaze").read_bytes() + (root / "rom").read_bytes()
    ).hexdigest()
    if args.desktop:
        project, rom = desktop(root, dec)
    else:
        project, rom = prepare(root, pack, files, dec, args.paired)
    if args.blank_nest:
        project = minish(project, {192: [0xC82] * 1024})
    layouts = reviewed_layouts(root, rom, dec, args.approve_layout, args.review)
    with tempfile.TemporaryDirectory(dir=dest.parent) as scratch:
        work = Path(scratch) / dest.name
        work.mkdir()

        def omit(path, names):
            return [
                name
                for name in names
                if name in (".git", ".context", "SaveStates", "iPad-Surfaces")
                or name.endswith((".sfc", ".build.json"))
                or (Path(path) / name).is_symlink()
            ]

        for folder in ("compiler-source", "source-native", "project", "assets"):
            require(not (root / folder).is_symlink(), "Expected local project folders")
            shutil.copytree(root / folder, work / folder, symlinks=True, ignore=omit)
        if args.approve_layout or args.review:
            (work / "compiler-source/Config/oosv_layouts.json").write_text(
                json.dumps(layouts, sort_keys=True, indent=2) + "\n"
            )
        (work / "project.yaze").write_bytes(project)
        (work / "rom").write_bytes(rom)
        if args.nest_module:
            from tablet_minish_build import prepare as prepare_nest

            prepare_nest(work, args.nest_module, dec)
        require(
            hashlib.sha256(
                (root / "project.yaze").read_bytes() + (root / "rom").read_bytes()
            ).hexdigest()
            == initial
            and all(path.read_bytes() == data for path, data in snapshot.items())
            and (not args.paired or paired_files(root, pack) == files),
            "Source changed while copying",
        )
        work.rename(dest)
    print(
        "Created review copy",
        dest,
        (
            "Test with --enable minish_module_1c."
            if args.nest_module
            else "Minish is project-only. Save in Yaze before promotion."
        ),
    )


if __name__ == "__main__":
    try:
        main()
    except (ValueError, IndexError, KeyError, TypeError, OSError, EOFError) as exc:
        sys.exit(f"Import stopped: {exc}")
