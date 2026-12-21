"""Paired surface saves. Never overwrite a running editor's project or ROM."""

import base64
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess
import tempfile

from tablet_surface_import import minish, RECORD


def sha(data):
    return hashlib.sha256(data).hexdigest()


def replace(path, data):
    fd, name = tempfile.mkstemp(dir=path.parent)
    try:
        with os.fdopen(fd, "wb") as handle:
            handle.write(data)
            handle.flush()
            os.fsync(handle.fileno())
        os.replace(name, path)
    finally:
        Path(name).unlink(missing_ok=True)


def folder(parent, name):
    dest = parent / name
    dest.mkdir(mode=0o700, exist_ok=True)
    if dest.is_symlink() or dest.resolve() != dest:
        raise ValueError("Redirected project directory")
    return dest


def native_page(root, project, rom, directory, source, tiles, conflict):
    """Apply only the selected M1 slot under the project's exclusive lock."""
    lock = root.parent / ".rom-editor.lock"
    start = subprocess.check_output(
        ["/bin/ps", "-o", "lstart=", "-p", str(os.getpid())], text=True
    ).strip()
    if not start:
        raise conflict()
    record = json.dumps(dict(owner="Yaze iPad", pid=os.getpid(), start=start)).encode()
    try:
        with lock.open("xb") as handle:
            handle.write(record)
    except FileExistsError:
        return "Mac project draft · editor open"
    try:
        path = root / "project.yaze"
        if path.is_symlink() or (root / "rom").is_symlink():
            raise conflict()
        field = re.search(rb"(?m)^minish_terrain=M1([0-9A-F]+)$", project)
        if field:
            data = field[1]
            slot = f"{source - 192:X}".encode()
            old = next(
                (i for i in range(0, len(data), RECORD) if data[i : i + 1] == slot),
                None,
            )
        else:
            old = None
        if old is not None:
            offset = field.start(1) + old + 24
            updated = (
                project[:offset]
                + "".join(f"{t:03X}" for t in tiles).encode()
                + project[offset + 3072 :]
            )
        else:
            updated = minish(project, {source: tiles})
        if updated != project:
            backup = directory / (sha(project) + ".before")
            if not backup.exists():
                replace(backup, project)
            if (
                backup.is_symlink()
                or backup.read_bytes() != project
                or path.read_bytes() != project
                or (root / "rom").read_bytes() != rom
                or lock.read_bytes() != record
            ):
                raise conflict()
            # An interrupted write can be retried against either exact image.
            replace(directory / "descriptor-next", sha(updated).encode())
            replace(path, updated)
        if path.read_bytes() != updated:
            raise conflict()
        replace(directory / "descriptor", sha(updated).encode())
        return "Saved to Mac · Minish"
    finally:
        if lock.exists() and lock.read_bytes() == record:
            lock.unlink()


def route(root, project, rom, config, area, request, pack, conflict):
    doc = request["surfaceV1"]
    anchor, version, kind, src, art = doc["identity"].split("-")
    source = int(src)
    tiles = doc["tiles"]
    if not (
        anchor == request["anchor"] == pack["anchor"]
        and version == pack["version"]
        and type(doc["host"]) is int
        and doc["host"] == area
        and isinstance(tiles, list)
        and len(tiles) == 1024
        and all(type(t) is int and 0 <= t < 4096 for t in tiles)
        and config.get("editor_lock_file") == "../.rom-editor.lock"
        and src == str(source)
        and re.fullmatch("[a-f0-9]{64}", version)
    ):
        raise conflict()
    if kind == "Minish":
        if not 192 <= source < 208 or doc["aliases"] != [source] or b"OOSM" in rom:
            raise conflict()
        atlas = pack["minishPreview"]
    elif kind == "Overlays":
        page = next((p for p in pack["overlays"] if p["source"] == source), None)
        if not page or doc["aliases"] != page["aliases"]:
            raise conflict()
        atlas = page["atlas"]
    else:
        raise conflict()
    if sha(base64.b64decode(atlas)) != art:
        raise conflict()
    directory = folder(folder(folder(root, "project"), "iPad-Surfaces"), version)
    if sha(project + rom) != version:
        if not any(
            (directory / key).is_file()
            and (directory / key).read_bytes() == sha(project).encode()
            for key in ("descriptor", "descriptor-next")
        ):
            raise conflict()
        if (
            sha(re.sub(rb"(?m)^minish_terrain=M1[0-9A-F]+\n", b"", project) + rom)
            != version
        ):
            raise conflict()
    elif b"minish_terrain=" in project:
        raise conflict()
    path = directory / f"{source:02X}.json"
    if path.is_symlink():
        raise conflict()
    data = json.dumps(
        dict(identity=doc["identity"], tiles=tiles, aliases=doc["aliases"], host=area),
        separators=(",", ":"),
    ).encode()
    current = path.read_bytes() if path.exists() else None
    if current != data:
        if (sha(current) if current else "") != request["previous"]:
            raise conflict()
        if current:
            replace(directory / (sha(current) + ".previous"), current)
        if (root / "project.yaze").read_bytes() != project or (
            root / "rom"
        ).read_bytes() != rom:
            raise conflict()
        replace(path, data)
    if path.read_bytes() != data:
        raise conflict()
    status = "Saved to Mac · BG draft"
    if kind == "Minish":
        status = native_page(root, project, rom, directory, source, tiles, conflict)
    return dict(
        identity=doc["identity"],
        tiles=tiles,
        revision=sha(data),
        area=area,
        staged=1,
        status=status,
    )
