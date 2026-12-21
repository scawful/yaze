"""Compile an M1 review copy against the pinned experimental Oracle module."""

import argparse
import hashlib
import os
from pathlib import Path
import re
import subprocess
import sys
import struct
from tablet_surface_import import (
    RECORD,
    compress,
    finalize_dictionary,
    fingerprints,
    require,
    unused_quads,
    write_blank,
)

BASE = "e084a63a3fb0c01fb3f186a5c54204327800ba12"
MODULE = "d4c590e6b244226369136cb273104a8ec26d5d25"
START = 0x28EF40
END = 0x28F000
DEFAULT = bytes.fromhex("3A3B3CFF534DFF5B00025B")


def records(project):
    fields = re.findall(rb"(?m)^minish_terrain=([^\r\n]+)", project)
    require(
        len(fields) == 1
        and re.fullmatch(rb"M1([0-9A-F][01][0-9A-F]{3094}){1,16}", fields[0]),
        "Expected M1 pages",
    )
    data = fields[0][2:]
    pages = {}
    for i in range(0, len(data), RECORD):
        slot = int(data[i : i + 1], 16)
        require(slot not in pages, "Duplicate page")
        pages[slot] = (
            int(data[i + 1 : i + 2]) * 64,
            bytes.fromhex(data[i + 2 : i + 24].decode()),
            [int(data[j : j + 3], 16) for j in range(i + 24, i + RECORD, 3)],
        )
    require(0 in pages, "Paint and save the nest on Minish $C0 first")
    return pages


def terrain(rom, pages, dec):
    dictionary = dec.decode_map32_table(rom)
    reverse = {quad: i for i, quad in reversed(list(enumerate(dictionary)))}
    free = unused_quads(rom, dec, dictionary)
    out = bytearray(rom)
    data = bytearray()
    pointers = [[], []]
    addresses = {}
    require(
        not any(rom[dec.snes_to_pc(START) : dec.snes_to_pc(END)]),
        "Minish stream space occupied",
    )
    for slot in range(16):
        tiles = pages.get(slot, (0, DEFAULT, [0] * 1024))[2]
        ids = []
        for k in range(256):
            i = k // 16 * 64 + k % 16 * 2
            quad = tuple(tiles[i + j] for j in (0, 1, 32, 33))
            if quad not in reverse:
                idx = next(free, None)
                require(idx is not None, "No unused Map32 entries")
                write_blank(out, dec, idx, quad)
                reverse[quad] = idx
            ids.append(reverse[quad])
        for row, shift in zip(pointers, (8, 0)):
            raw = bytes((idx >> shift) & 255 for idx in ids)
            if raw not in addresses:
                addresses[raw] = START + len(data)
                data.extend(compress(raw))
            row.append(addresses[raw])
    require(
        START + len(data) <= END,
        f"Minish stream budget exceeded ({len(data)} of {END - START} bytes). Simplify the terrain or keep it as a project draft.",
    )
    result = finalize_dictionary(rom, out, dec, dictionary, True)
    require(fingerprints(rom, dec) == fingerprints(result, dec), "Background change")
    return result, data, pointers


def assemble(code, pages, data, pointers):
    path = code / "Masks/minish_rows.asm"
    asm = path.read_text()

    def line(values, mode="db"):
        return "  " + mode + " " + ", ".join(f"${v:02X}" for v in values) + "\n"

    looks = [pages.get(i, (0, DEFAULT, None)) for i in range(16)]
    for name, index in [("MainPalette", 8), ("PaletteSet", 9), ("Animated", 10)]:
        asm, n = re.subn(
            r"(?m)^MinishRows_" + name + r":.*$",
            "MinishRows_" + name + ":\n" + line([look[index] for _, look, _ in looks]),
            asm,
        )
        require(n == 1, "Unexpected look row")
    i = asm.index("MinishRows_Gfx:")
    j = asm.index("; World of a Minish area", i)
    asm = (
        asm[:i]
        + "MinishRows_Gfx:\n"
        + "".join(line(look[:8]) for _, look, _ in looks)
        + asm[j:]
    )
    i = asm.index("MinishRows_World:")
    j = asm.index("MinishRows_End:", i)
    tail = asm[j:]
    asm = asm[:i] + "MinishRows_World:\n" + line([world for world, _, _ in looks] + [0])
    asm += (
        "MinishRows_Map32High:\n"
        + line(pointers[0], "dl")
        + "MinishRows_Map32Low:\n"
        + line(pointers[1], "dl")
    )
    asm += "pushpc\norg $28EF40 ; @manifest-org-bank=$28\nMinishTerrain_Streams:\n"
    asm += "".join(line(data[k : k + 16]) for k in range(0, len(data), 16))
    asm += "assert pc() <= $28F000\npullpc\n" + tail
    path.write_text(asm)
    path = code / "Masks/minish_warps.asm"
    asm = path.read_text()
    i = asm.index("  ; PLACEHOLDER door into Minish world")
    j = asm.index("  endif", i)
    path.write_text(
        asm[:i]
        + """  ; Shrine beach. Walk left through the west-bank root as Minish.
  %MinishWarpEntry(!MINISH_WARP_SRC_OW,$0091,14,15,34,35,$04,!MINISH_WARP_DST_OOSM,$00C0,$00F8,$0100,$00)
  ; South edge returns to sand east of the root, facing away.
  %MinishWarpEntry(!MINISH_WARP_SRC_OW,$00C0,28,35,58,61,$02,!MINISH_WARP_DST_OW,$0091,$0280,$0508,$06)
"""
        + asm[j:]
    )


def prepare(root, oracle, dec):
    code = root / "compiler-source"
    project = (root / "project.yaze").read_bytes()
    rom = (root / "rom").read_bytes()
    require(
        not (root / "project.yaze.native-save.json").exists(),
        "Use a new tablet review copy",
    )
    pages = records(project)
    check_nest(rom, pages, dec)
    old = hashlib.sha1(rom).hexdigest().encode()
    require(project.count(b"expected_hash=" + old) == 1, "Stale descriptor")
    new, data, ptrs = terrain(rom, pages, dec)
    require(
        not any(
            (code / name).is_symlink()
            for name in ("Masks", "Overworld", "Core", "Config", "Scripts")
        ),
        "Redirected compiler source",
    )
    patch = subprocess.check_output(
        [
            "git",
            "-C",
            str(oracle),
            "diff",
            "--no-ext-diff",
            BASE,
            MODULE,
            "--",
            ":!Tests",
        ]
    )
    require(
        hashlib.sha256(patch).hexdigest()
        == "a6e6df94b9a7a23dccfdae70be392825732aef930d37ffbc946ba219fd862dea",
        "Unexpected Oracle module patch",
    )
    # Do not discover a parent repository when a test copy lives under
    # build/. Git otherwise skips patches outside the worktree prefix.
    env = dict(os.environ, GIT_CEILING_DIRECTORIES=str(code.resolve().parent))
    for args in (["--check"], []):
        subprocess.run(
            ["git", "apply", *args, "-"], input=patch, cwd=code, check=True, env=env
        )
    assemble(code, pages, data, ptrs)
    route_music(code)
    (root / "rom").write_bytes(new)
    (root / "project.yaze").write_bytes(
        project.replace(
            b"expected_hash=" + old,
            b"expected_hash=" + hashlib.sha1(new).hexdigest().encode(),
        )
    )
    print("Minish authored", list(pages), "stream bytes", len(data), flush=True)


def route_music(code):
    """Keep C0-CF indices out of the HUD buffer immediately after music."""
    for name in (
        "music_cache",
        "special_overworld_transitions",
        "great_sea_music",
        "ZSCustomOverworld",
    ):
        path = code / "Overworld" / (name + ".asm")
        asm = path.read_text()
        original = asm.splitlines(keepends=True)
        target = ("Oracle_" if name == "ZSCustomOverworld" else "") + "MinishRows_Music"
        asm, n = re.subn(r"LDA\.l !OverworldMusicCache, *X", "JSL " + target, asm)
        require(n > 0, "Music reader moved")
        if name == "ZSCustomOverworld":
            asm, n = re.subn(
                r"\$BF : dl !OverworldMusicCache", "$22 : dl " + target, asm
            )
            require(n == 5, "Unexpected inline music reads")
        # Preserve the stock compiler path when the experiment is disabled.
        lines = []
        for old, new in zip(original, asm.splitlines(keepends=True), strict=True):
            if old == new or old.lstrip().startswith(";"):
                lines.append(old)
            else:
                lines.extend(
                    [
                        "if !ENABLE_MINISH_MODULE_1C == 1\n",
                        new,
                        "else\n",
                        old.partition(";")[0].rstrip() + "\n",
                        "endif\n",
                    ]
                )
        path.write_text("".join(lines))
    path = code / "Masks/minish_rows.asm"
    text = path.read_text()
    # Read the Shrine's current music for the test world. The final load
    # preserves the original N/Z semantics and leaves C/V, X, Y and DBR alone.
    codeblock = """; M8 music byte reader, X8 or X16. Do not index into HUD storage.
MinishRows_Music:
  PHP : REP #$10
  CPX.w #$00C0 : BCC .ordinary
  CPX.w #$00D0 : BCS .ordinary
  PLP
  LDA.l !OverworldMusicCache+$91
  RTL
.ordinary
  PLP
  LDA.l !OverworldMusicCache,X
  RTL
assert pc() <= $28EF40

"""
    path.write_text(text.replace("MinishRows_End:", codeblock + "MinishRows_End:"))


def check_nest(rom, pages, dec):
    count, tables = dec._native_table_addresses(rom)
    require(count == 192, "Need the 192-map Shrine beach")
    floor = dec.decode_map16_grid(rom, 0x91, dec.decode_map32_table(rom), tables)
    require(
        floor[17][7] == 0x7AE and floor[17][8] == 0xC82,
        "Shrine root or return tile moved",
    )
    for name, value in (("transition_x", 512), ("transition_y", 1024)):
        require(
            int.from_bytes(rom[tables[name] + 290 : tables[name] + 292], "little")
            == value,
            "Shrine camera moved",
        )
    _, _, entries = dec.lnl.read_native_directory(rom, experimental_page_tile16=True)
    addr, n = entries[413]
    pos = dec.snes_to_pc(addr)
    local = dec.lnl.decode_page_tile16(rom[pos : pos + 12 * n], count)

    def types(tile, area):
        words = local.get(
            (area, tile),
            struct.unpack("<4H", bytes.fromhex(dec.tile16_definition(rom, tile))),
        )
        return [rom[0x71459 + (w & 511)] for w in words]

    require(
        types(0x7AE, 145) == [0x65] * 4 and types(0xC82, 145) == [0] * 4,
        "Shrine collision changed",
    )
    tiles = pages[0][2]
    for y in (16, 17, 29, 30):
        for x in (15, 16):
            require(
                types(tiles[y * 32 + x], 192) == [0] * 4,
                f"Keep the nest landing and exit clear at {x},{y}",
            )


def verify(root, dec):
    project = (root / "project.yaze").read_bytes()
    pages = records(project)
    rom = (root / "source-native/Roms/oos168x.sfc").read_bytes()
    directory = rom[0x2EFF80:0x2EFFAF]
    require(directory[:8] == b"OOSM\x01\xc0\x10\x04", "Missing native Minish directory")
    rows = [dec.snes_to_pc(dec.read_u24(directory, i)) for i in range(8, 47, 3)]
    require(
        all(0x146600 <= p < 0x147000 for p in rows), "Unexpected Minish row address"
    )
    dictionary = dec.decode_map32_table(rom)
    for slot in range(16):
        world, look, expected = pages.get(slot, (0, DEFAULT, [0] * 1024))
        planes = []
        for offset in rows[:2]:
            address = dec.read_u24(rom, offset + slot * 3)
            require(START <= address < END, "Minish points outside owned stream space")
            planes.append(
                dec.lz2_decompress_ow(rom, dec.snes_to_pc(address), max_output=256)
            )
        actual = [-1] * 1024
        for k, (hi, lo) in enumerate(zip(*planes, strict=True)):
            i = k // 16 * 64 + k % 16 * 2
            for delta, tile in zip((0, 1, 32, 33), dictionary[hi * 256 + lo]):
                actual[i + delta] = tile
        require(actual == expected, f"Terrain changed on {slot + 192:02X}")
        require(
            [rom[p + slot] for p in rows[2:5]] == [0, 192 + slot, world],
            "Bad page identity",
        )
        gfx = rows[5] + 8 * slot
        require(
            rom[gfx : gfx + 8] + bytes(rom[p + slot] for p in rows[6:9]) == look,
            "Bad page graphics",
        )
    for row in ("0191000e0f22230402c000f800000100", "01c0001c233a3d020391008002080506"):
        require(rom.count(bytes.fromhex(row)) == 1, "Missing or duplicate nest route")
    print(
        "Compiled Minish readback passed for all 16 slots, looks, world bits and both nest warps."
    )


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--decoder", required=True, type=Path)
    parser.add_argument("--verify", required=True, type=Path)
    args = parser.parse_args()
    sys.path.insert(0, str(args.decoder.resolve()))
    import check_tile16_pins as dec

    verify(args.verify, dec)


if __name__ == "__main__":
    main()
