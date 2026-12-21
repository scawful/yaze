"""Resolve static Tile16 art against this private host's fixed base image."""

import json
import os
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory

from PIL import Image


from storage import private as _PRIVATE

_CATALOG = Path.home() / ".local/yaze/daily/current/z3ed"


def atlas(map_id: int, tiles: list[int]) -> dict[int, Image.Image]:
    """Return independent 16x16 RGBA crops, never labels or placeholder cells."""
    if type(map_id) is not int or not 0 <= map_id < 0xC0:
        raise ValueError("Catalog map must be in 00..BF")
    if any(type(t) is not int or not 0 <= t <= 0xFFFF for t in tiles):
        raise ValueError("Invalid Tile16 ID")
    wanted = set(tiles)
    if not wanted:
        return {}
    if len(wanted) > 1024:
        raise ValueError("More than one map of distinct tiles")
    with TemporaryDirectory(prefix="atlas-", dir=_PRIVATE) as work:
        sheet = Path(work) / "tiles.png"
        manifest = Path(work) / "tiles.json"
        command = [
            "/usr/bin/nice",
            "-n",
            "15",
            str(_CATALOG),
            "overworld-tile16-catalog",
            f"--project-context={_PRIVATE / 'art/world.yaze'}",
            f"--rom={_PRIVATE / 'base.sfc'}",
            f"--map=0x{map_id:02X}",
            "--tiles=" + ",".join(f"0x{t:04X}" for t in sorted(wanted)),
            "--experimental-page-tile16",
            "--limit=0",
            "--scale=1",
            "--columns=16",
            f"--out-png={sheet}",
            f"--out-json={manifest}",
        ]
        result = subprocess.run(
            command,
            cwd=work,
            timeout=45,
            stdin=subprocess.DEVNULL,
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
            env={
                "HOME": work,
                "TMPDIR": work,
                "XDG_CONFIG_HOME": work,
                "PATH": os.defpath,
                "LC_ALL": "C",
            },
        )
        if result.returncode != 0:
            raise ValueError(f"Catalog unavailable for map {map_id:02X}")
        info = json.loads(manifest.read_bytes())
        if (
            int(info["map"], 16) != map_id
            or info["scale"] != 1
            or info["returned_count"] != len(wanted)
        ):
            raise ValueError("Incomplete or mismatched map catalog")
        art = {}
        with Image.open(sheet) as source:
            if source.size != (info["png_width"], info["png_height"]):
                raise ValueError("Catalog dimensions do not match")
            for entry in info["tiles"]:
                tid = int(entry["tile16"], 16)
                if tid not in wanted or tid in art or not entry["graphics_safe"]:
                    raise ValueError(f"Missing or unsafe graphics for Tile16 {tid:03X}")
                # RenderTile16ContactSheet stores the pixel origin of the blit
                # in cell.x/y, after the title, card border, and collision bar.
                x, y = entry["cell"]["x"], entry["cell"]["y"]
                if not (0 <= x <= source.width - 16 and 0 <= y <= source.height - 16):
                    raise ValueError("Tile lies outside contact sheet")
                art[tid] = source.crop((x, y, x + 16, y + 16)).convert("RGBA")
        if art.keys() != wanted:
            raise ValueError("Catalog omitted one or more tiles")
        return art
