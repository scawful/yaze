#!/usr/bin/env python3
"""Control the native editor through its guarded loopback API, without dialogs.

Example:
  yaze_editor_control.py --launch project-open /absolute/project.yaze --room 0x65
  yaze_editor_control.py proposal-load /absolute/proposal.json
  yaze_editor_control.py panel-hide dungeon.object_tile_editor
  yaze_editor_control.py status > /absolute/expected-editor.json
  yaze_editor_control.py workspace-view-open room 0xe8 --placement detached \
    --expected-state /absolute/expected-editor.json
  yaze_editor_control.py project-rom-swap /absolute/candidate.sfc \
    --sha256 <candidate-sha256> --expected-state /absolute/expected-editor.json
  yaze_editor_control.py proposal-offer /absolute/draft.json \
    --out-dir /absolute/proposals

proposal-offer reads the live map (unsaved edits included) for each draft cell,
keeps authored `expected` tiles, and captures missing originals on first offer.
Re-offer in the same <out-dir> to reuse the originals in <id>/proposal.json. The draft is {id, title, author, why, map_id,
cells: [{x, y, proposed, expected?}], attachments: [{path, caption}]}. A draft with
`groups` or `notes` becomes a v2 packet: groups: [{id, label, color, why}],
each cell names its `group` and may give its own `map_id` (up to 4096 cells
over several maps, one live read per map), and notes: [{group, map_id,
type: marker|path|actor|rect, points: [[x, y], ...], label}] in map pixels are
drawn on the canvas but never applied (an actor point is the sprite's
top-left). The person accepts, rejects or comments on each group. Up to 4 optional
PNG attachments (mockups, before/after renders) are copied into
<out-dir>/<id>/attachments/ and shown next to the proposal; a relative path is
read from the draft's folder. Nothing is written to the map until the person at
the editor accepts; their decisions land in <out-dir>/<id>/feedback-<id>.json.

board-write copies a review board ({id, title, why, author, group, subject,
status, order, media: [{path, kind, caption}], comments, details}) into
<boards-dir>/<id>/ without contacting the editor. The Agent editor's Review
Boards panel lists it; replies land in <boards-dir>/<id>/feedback-<id>.json.

--launch starts /Applications/yaze.app only if no Yaze process is running.
An already running app without --editor_control must be restarted deliberately.
ROM swap updates the project descriptor only after exact identity and digest
checks. The client never saves pending edits, discards, edits ROM bytes, or
closes a running app. A rejected swap is never retried with a refreshed identity.
"""
import argparse
import hashlib
import json
import os
import re
from pathlib import Path
import subprocess
import sys
import tempfile
import time
import urllib.error
import urllib.request

PROTOCOL = "yaze-editor-control/v1"
PROPOSAL_SCHEMA = "yaze.overworld_live_proposal.v1"
PROPOSAL_SCHEMA_V2 = "yaze.overworld_live_proposal.v2"
MAX_CELLS_V1 = 1024
MAX_CELLS_V2 = 4096
MAX_GROUPS = 64
MAX_NOTES = 256
NOTE_TYPES = {"marker": 1, "actor": 1, "rect": 2, "path": None}
PROPOSAL_ID = re.compile(r"[A-Za-z0-9._-]{1,64}")
MAX_ATTACHMENTS = 4
MAX_ATTACHMENT_BYTES = 8 << 20
PNG_SIGNATURE = b"\x89PNG\r\n\x1a\n"


def digest(value):
    if not isinstance(value, str) or len(value) != 64 or any(
            char not in "0123456789abcdef" for char in value):
        raise ValueError("SHA256 must contain 64 lowercase hexadecimal characters")
    return value


def read_expected_identity(expected_state):
    """Use a caller-retained status receipt, never a freshly probed identity."""
    receipt = json.loads(expected_state.expanduser().read_text())
    if (not isinstance(receipt, dict) or receipt.get("protocol") != PROTOCOL or
            receipt.get("status") != "ok" or not isinstance(receipt.get("state"), dict)):
        raise ValueError("Expected state must be a successful editor status receipt")
    state = receipt["state"]
    expected = {key: state.get(key) for key in
                ("pid", "session_id", "project_path", "rom_path", "rom_sha256")}
    for key in ("pid", "session_id"):
        value = expected[key]
        if type(value) is not int or value < 0 or (key == "pid" and value == 0):
            raise ValueError(f"Expected state has no valid {key}")
    for key in ("project_path", "rom_path"):
        value = expected[key]
        if not isinstance(value, str) or "\0" in value or not Path(value).is_absolute():
            raise ValueError(f"Expected state has no absolute {key}")
    digest(expected["rom_sha256"])
    return expected


def swap_request(path, sha256, expected_state):
    return {"command": "project.rom.swap", "path": str(path.expanduser().resolve()),
            "candidate_sha256": digest(sha256),
            "expected": read_expected_identity(expected_state)}


def proposal_draft(path):
    """Checks a draft before anything is sent; the editor checks it again."""
    draft = json.loads(path.expanduser().read_text())
    if not isinstance(draft, dict):
        raise ValueError("Draft must be a JSON object")
    proposal_id = draft.get("id")
    if (not isinstance(proposal_id, str) or not PROPOSAL_ID.fullmatch(proposal_id)
            or set(proposal_id) == {"."}):
        raise ValueError("Draft id must be 1-64 characters of [A-Za-z0-9._-]")
    if not isinstance(draft.get("title"), str) or not draft["title"]:
        raise ValueError("Draft title is required")
    for field in ("author", "why"):
        if not isinstance(draft.get(field, ""), str):
            raise ValueError(f"Draft {field} must be a string")
    v2 = "groups" in draft or "notes" in draft
    draft["_v2"] = v2
    if "map_id" in draft or not v2:
        if type(draft.get("map_id")) is not int or draft["map_id"] < 0:
            raise ValueError("Draft map_id must be a nonnegative integer")
    groups = draft.get("groups", [])
    if v2:
        if not isinstance(groups, list) or not 1 <= len(groups) <= MAX_GROUPS:
            raise ValueError(f"Draft groups must be a list of 1-{MAX_GROUPS} objects")
        for group in groups:
            if (not isinstance(group, dict) or not isinstance(group.get("id"), str)
                    or not PROPOSAL_ID.fullmatch(group["id"])):
                raise ValueError("Each group needs an id of [A-Za-z0-9._-]")
            for field in ("label", "color", "why"):
                if not isinstance(group.get(field, ""), str):
                    raise ValueError(f"Group {group['id']} {field} must be a string")
        names = [group["id"] for group in groups]
        if len(set(names)) != len(names):
            raise ValueError("Draft repeats a group id")
    group_ids = {group["id"] for group in groups}
    limit = MAX_CELLS_V2 if v2 else MAX_CELLS_V1
    cells = draft.get("cells")
    if not isinstance(cells, list) or not 1 <= len(cells) <= limit:
        raise ValueError(f"Draft needs 1-{limit} cells")
    seen = set()
    for cell in cells:
        if not isinstance(cell, dict) or any(
                type(cell.get(key)) is not int for key in ("x", "y", "proposed")):
            raise ValueError("Each draft cell needs integer x, y and proposed")
        map_id = cell.get("map_id", draft.get("map_id")) if v2 else draft["map_id"]
        if type(map_id) is not int or map_id < 0:
            raise ValueError(f"Cell ({cell['x']},{cell['y']}) needs a map_id")
        cell["map_id"] = map_id
        where = f"({cell['x']},{cell['y']}) on map 0x{map_id:02X}"
        if not (0 <= cell["x"] < 32 and 0 <= cell["y"] < 32):
            raise ValueError(f"Cell {where} is outside the 32x32 map")
        if not 0 <= cell["proposed"] <= 0xFFFF:
            raise ValueError(f"Cell {where} proposed is not a Tile16 ID")
        if "expected" in cell and (type(cell["expected"]) is not int or
                                   not 0 <= cell["expected"] <= 0xFFFF):
            raise ValueError(f"Cell {where} expected is not a Tile16 ID")
        if v2 and cell.get("group") not in group_ids:
            raise ValueError(f"Cell {where} needs a group from the draft groups")
        if (map_id, cell["x"], cell["y"]) in seen:
            raise ValueError(f"Draft repeats cell {where}")
        seen.add((map_id, cell["x"], cell["y"]))
    notes = draft.get("notes", [])
    if not isinstance(notes, list) or len(notes) > MAX_NOTES:
        raise ValueError(f"Draft notes must be a list of at most {MAX_NOTES}")
    for note in notes:
        if not isinstance(note, dict) or note.get("type") not in NOTE_TYPES:
            raise ValueError("Each note needs a type: marker, path, actor or rect")
        if "group" in note and note["group"] not in group_ids:
            raise ValueError(f"Note names unknown group {note['group']!r}")
        points = note.get("points")
        if (not isinstance(points, list) or any(
                not isinstance(p, list) or len(p) != 2 or
                any(type(v) is not int for v in p) for p in points)):
            raise ValueError("Note points must be [x, y] integer pairs in map pixels")
        want = NOTE_TYPES[note["type"]]
        # An actor is one spot, or a move [from, to].
        allowed = ((1, 2) if note["type"] == "actor" else
                   (want,) if want is not None else None)
        if (allowed is not None and len(points) not in allowed) or (
                allowed is None and len(points) < 2):
            raise ValueError(f"A {note['type']} note has the wrong number of points")
    requires = draft.get("requires", [])
    if not isinstance(requires, list):
        raise ValueError("Draft requires must be a list")
    for item in requires:
        if not isinstance(item, dict) or item.get("kind") != "tile16_define":
            raise ValueError("Each requires entry needs kind tile16_define")
        ids = item.get("ids")
        if not isinstance(ids, list) or not ids or any(
                not (type(v) is int or (isinstance(v, str) and v[:2].lower() == "0x"))
                for v in ids):
            raise ValueError("requires ids must be integers or 0x hex strings")
    attachments = draft.get("attachments", [])
    if not isinstance(attachments, list) or len(attachments) > MAX_ATTACHMENTS:
        raise ValueError(f"Draft attachments must be a list of at most {MAX_ATTACHMENTS}")
    for item in attachments:
        if not isinstance(item, dict) or not isinstance(item.get("path"), str):
            raise ValueError("Each attachment needs a string path")
        caption = item.get("caption", "")
        if not isinstance(caption, str) or len(caption) > 200:
            raise ValueError("Attachment caption must be a string of at most 200 characters")
        source = Path(item["path"]).expanduser()
        if not source.is_absolute():
            source = path.expanduser().resolve().parent / source
        if source.suffix.lower() != ".png" or not source.is_file():
            raise ValueError(f"Attachment is not a PNG file: {source}")
        if source.stat().st_size > MAX_ATTACHMENT_BYTES:
            raise ValueError(f"Attachment is larger than 8 MiB: {source}")
        with source.open("rb") as handle:
            if handle.read(8) != PNG_SIGNATURE:
                raise ValueError(f"Attachment is not a PNG file: {source}")
        item["path"] = str(source)
    return draft


def write_file_no_follow(path, data):
    """Writes bytes to `path`, refusing a symlink (or other non-file) there."""
    flags = os.O_WRONLY | os.O_CREAT | os.O_TRUNC | getattr(os, "O_NOFOLLOW", 0)
    if path.is_symlink() or (path.exists() and not path.is_file()):
        raise ValueError(f"Refusing to write through a non-regular file: {path}")
    descriptor = os.open(path, flags, 0o644)
    with os.fdopen(descriptor, "wb") as handle:
        handle.write(data)


def packet_folder(out_dir, proposal_id):
    """`<out-dir>/<id>`, created as a real directory (never a symlink)."""
    root = out_dir.expanduser().resolve()
    folder = root / proposal_id
    if folder.is_symlink():
        raise ValueError(f"Proposal folder is a symlink: {folder}")
    folder.mkdir(parents=True, exist_ok=True)
    if folder.resolve().parent != root:
        raise ValueError(f"Proposal folder resolves outside {root}: {folder}")
    return folder


def copy_attachments(draft, folder):
    """Copies draft PNGs beside the packet; returns packet attachment entries."""
    entries = []
    if not draft.get("attachments"):
        return entries
    directory = folder / "attachments"
    if directory.is_symlink():
        raise ValueError(f"Attachment folder is a symlink: {directory}")
    directory.mkdir(parents=True, exist_ok=True)
    if directory.resolve() != folder.resolve() / "attachments":
        raise ValueError(f"Attachment folder resolves outside {folder}")
    for index, item in enumerate(draft["attachments"], start=1):
        data = Path(item["path"]).read_bytes()
        name = re.sub(r"[^A-Za-z0-9._-]", "_", Path(item["path"]).stem)[:48] or "image"
        relative = f"attachments/{index}-{name}.png"
        write_file_no_follow(folder / relative, data)
        entries.append({"path": relative, "sha256": hashlib.sha256(data).hexdigest(),
                        "caption": item.get("caption", "")})
    return entries


def draft_maps(draft):
    """Map IDs in first-seen order."""
    return list(dict.fromkeys(cell["map_id"] for cell in draft["cells"]))


def prior_originals(path, proposal_id):
    """Load the previous offer's guards, including previously omitted cells."""
    if path.is_symlink() or (path.exists() and not path.is_file()):
        raise ValueError(f"Expected a regular proposal packet: {path}")
    if not path.exists():
        return {}
    packet = json.loads(path.read_text())
    if (not isinstance(packet, dict) or packet.get("id") != proposal_id or
            packet.get("schema") not in (PROPOSAL_SCHEMA, PROPOSAL_SCHEMA_V2)):
        raise ValueError(f"Previous packet does not match proposal {proposal_id}")
    originals = {}
    for field in ("cells", "retained_originals"):
        cells = packet.get(field, [] if field == "retained_originals" else None)
        if not isinstance(cells, list):
            raise ValueError(f"Invalid {field} in {path}")
        for cell in cells:
            if not isinstance(cell, dict):
                raise ValueError(f"Invalid original tile in {path}")
            key = (cell.get("map_id", packet.get("map_id")), cell.get("x"), cell.get("y"))
            value = cell.get("expected")
            if (not all(type(v) is int for v in key) or key in originals or
                    type(value) is not int or not 0 <= value <= 0xFFFF):
                raise ValueError(f"Invalid original tile in {path}")
            originals[key] = value
    return originals


def proposal_packet(draft, reads, originals=None):
    """Packet + expected identity from overworld.cells.read responses.

    `reads` holds one response per map (a single response is accepted for a
    one-map draft). Every read must report the same editor identity. Cells
    whose original equals `proposed` have no authored change and are omitted. Returns (packet, expected, unchanged_cells).
    """
    if isinstance(reads, dict):
        reads = [reads]
    live, identity = {}, None
    for read in reads:
        if read.get("status") != "ok":
            raise RuntimeError("Live map read failed: " + str(read.get("error", read)))
        state = read.get("state") or {}
        expected = {key: state.get(key) for key in
                    ("pid", "session_id", "project_path", "rom_path", "rom_sha256")}
        if any(value is None for value in expected.values()):
            raise RuntimeError("Editor has no loaded project ROM identity")
        if identity is not None and expected != identity:
            raise RuntimeError("Editor identity changed between map reads")
        identity = expected
        for cell in read["cells"]:
            live[(read.get("map_id"), cell["x"], cell["y"])] = cell["tile16"]
    v2 = draft.get("_v2", False)
    originals = {} if originals is None else originals
    retained = dict(originals)
    cells, unchanged = [], []
    for cell in draft["cells"]:
        map_id = cell.get("map_id", draft.get("map_id"))
        key = (map_id, cell["x"], cell["y"])
        if key not in live:
            raise RuntimeError(f"Live map read did not return cell {key}")
        original = cell.get("expected", originals.get(key, live[key]))
        if key in originals and original != originals[key]:
            raise ValueError(f"Revision changes the original tile at {key}")
        if original == cell["proposed"]:
            retained[key] = original
            unchanged.append({"map_id": map_id, "x": key[1], "y": key[2]} if v2
                             else {"x": key[1], "y": key[2]})
            continue
        retained.pop(key, None)
        entry = {"x": key[1], "y": key[2], "expected": original,
                 "proposed": cell["proposed"]}
        if v2:
            entry = {"map_id": map_id, "group": cell["group"], **entry}
        cells.append(entry)
    if not cells:
        raise RuntimeError("No draft cell changes its original tile")
    packet = {"schema": PROPOSAL_SCHEMA_V2 if v2 else PROPOSAL_SCHEMA,
              "id": draft["id"], "title": draft["title"],
              "author": draft.get("author", ""), "why": draft.get("why", "")}
    if "map_id" in draft:
        packet["map_id"] = draft["map_id"]
    if v2:
        packet["groups"] = [{key: group[key] for key in ("id", "label", "color", "why")
                             if key in group} for group in draft["groups"]]
    packet["cells"] = cells
    if retained:
        # No-op and withdrawn cells are never offered to the editor. If they
        # return in a later draft, the original guard still belongs to this ID.
        packet["retained_originals"] = [
            {"map_id": m, "x": x, "y": y, "expected": value}
            for (m, x, y), value in sorted(retained.items())]
    if v2 and draft.get("notes"):
        packet["notes"] = [{key: note[key] for key in
                            ("group", "map_id", "type", "points", "label")
                            if key in note} for note in draft["notes"]]
    if v2 and draft.get("requires"):
        # Tile16 IDs that must be defined before Accept; yaze checks them.
        packet["requires"] = [{key: item[key] for key in ("kind", "ids", "defs")
                               if key in item} for item in draft["requires"]]
    return packet, identity, unchanged


def offer_proposal(port, draft, out_dir):
    """Read live cells (one read per map), write the packet, and offer it.

    Never retries.
    """
    reads = []
    for map_id in draft_maps(draft):
        read = command(port, {
            "command": "overworld.cells.read", "map_id": map_id,
            "cells": [{"x": c["x"], "y": c["y"]} for c in draft["cells"]
                      if c["map_id"] == map_id]})
        if read.get("status") != "ok":
            raise RuntimeError("Live map read failed: " + str(read.get("error", read)))
        reads.append(read)
    folder = packet_folder(out_dir, draft["id"])
    path = folder / "proposal.json"
    packet, expected, unchanged = proposal_packet(
        draft, reads, prior_originals(path, draft["id"]))
    attachments = copy_attachments(draft, folder)
    if attachments:
        packet["attachments"] = attachments
    data = (json.dumps(packet, indent=2) + "\n").encode()
    tmp = tempfile.NamedTemporaryFile(dir=folder, delete=False)
    try:
        with tmp:
            tmp.write(data)
        os.replace(tmp.name, path)
    finally:
        Path(tmp.name).unlink(missing_ok=True)
    result = command(port, {"command": "proposal.offer", "path": str(path),
                            "proposal_sha256": hashlib.sha256(data).hexdigest(),
                            "expected": expected})
    result["packet_path"] = str(path)
    result["unchanged_cells"] = unchanged
    return result


BOARD_SCHEMA = "yaze.review_board.v1"
BOARD_ID = re.compile(r"[A-Za-z0-9._-]{1,96}")
MAX_BOARD_MEDIA = 8
MAX_BOARD_MEDIA_BYTES = 64 << 20
BOARD_TEXT_FIELDS = ("why", "author", "group", "created_at", "status", "status_reason")


def default_boards_dir():
    """`$YAZE_APP_DATA_DIR/review_boards`, else `~/.yaze/review_boards`."""
    base = os.environ.get("YAZE_APP_DATA_DIR")
    return (Path(base) if base else Path.home() / ".yaze") / "review_boards"


def board_draft(path):
    """Checks a review-board draft. Media paths may be relative to the draft."""
    draft = json.loads(path.expanduser().read_text())
    if not isinstance(draft, dict):
        raise ValueError("Board draft must be a JSON object")
    board_id = draft.get("id")
    if (not isinstance(board_id, str) or not BOARD_ID.fullmatch(board_id)
            or set(board_id) == {"."}):
        raise ValueError("Board id must be 1-96 characters of [A-Za-z0-9._-]")
    if not isinstance(draft.get("title"), str) or not draft["title"]:
        raise ValueError("Board title is required")
    for field in BOARD_TEXT_FIELDS:
        if not isinstance(draft.get(field, ""), str):
            raise ValueError(f"Board {field} must be a string")
    media = draft.get("media")
    if not isinstance(media, list) or not 1 <= len(media) <= MAX_BOARD_MEDIA:
        raise ValueError(f"Board needs 1-{MAX_BOARD_MEDIA} media files")
    for item in media:
        if not isinstance(item, dict) or not isinstance(item.get("path"), str):
            raise ValueError("Each media entry needs a string path")
        source = Path(item["path"]).expanduser()
        if not source.is_absolute():
            source = path.expanduser().resolve().parent / source
        kind = item.get("kind", "image")
        if kind not in ("image", "video"):
            raise ValueError(f"Media kind must be image or video: {source}")
        if not source.is_file() or source.is_symlink():
            raise ValueError(f"Media is not a regular file: {source}")
        if source.stat().st_size > MAX_BOARD_MEDIA_BYTES:
            raise ValueError(f"Media is larger than 64 MiB: {source}")
        if kind == "image":
            with source.open("rb") as handle:
                if source.suffix.lower() != ".png" or handle.read(8) != PNG_SIGNATURE:
                    raise ValueError(f"Image media must be a PNG file: {source}")
        expected = item.get("sha256")
        if expected is not None and (not isinstance(expected, str) or len(expected) != 64):
            raise ValueError(f"Media sha256 must be 64 hex characters: {source}")
        item["path"] = str(source)
        item["kind"] = kind
    return draft


def write_board(draft, boards_dir):
    """Copies media into <boards-dir>/<id>/media/ and writes board.json.

    Offline: no editor is contacted. A given `sha256` must match the source.
    Re-running replaces board.json and media; feedback-<id>.json is kept.
    """
    folder = packet_folder(boards_dir, draft["id"])
    directory = folder / "media"
    if directory.is_symlink():
        raise ValueError(f"Media folder is a symlink: {directory}")
    directory.mkdir(parents=True, exist_ok=True)
    if directory.resolve() != folder.resolve() / "media":
        raise ValueError(f"Media folder resolves outside {folder}")
    entries = []
    for index, item in enumerate(draft["media"], start=1):
        data = Path(item["path"]).read_bytes()
        digest = hashlib.sha256(data).hexdigest()
        if item.get("sha256") and item["sha256"] != digest:
            raise ValueError(f"Media does not match its sha256: {item['path']}")
        source = Path(item["path"])
        name = re.sub(r"[^A-Za-z0-9._-]", "_", source.stem)[:48] or "media"
        suffix = ".png" if item["kind"] == "image" else (
            re.sub(r"[^A-Za-z0-9.]", "", source.suffix.lower())[:8] or ".bin")
        relative = f"media/{index}-{name}{suffix}"
        write_file_no_follow(folder / relative, data)
        entry = {"path": relative, "sha256": digest, "kind": item["kind"],
                 "caption": item.get("caption", "")}
        for key in ("width", "height"):
            if type(item.get(key)) is int:
                entry[key] = item[key]
        entries.append(entry)
    board = {"schema": BOARD_SCHEMA, "id": draft["id"], "title": draft["title"]}
    for field in BOARD_TEXT_FIELDS:
        if draft.get(field):
            board[field] = draft[field]
    if type(draft.get("order")) is int:
        board["order"] = draft["order"]
    for field in ("subject", "supersedes", "superseded_by", "details", "comments"):
        if draft.get(field):
            board[field] = draft[field]
    board["media"] = entries
    path = folder / "board.json"
    write_file_no_follow(path, (json.dumps(board, indent=2) + "\n").encode())
    return {"status": "ok", "board_path": str(path), "media": len(entries)}


def command(port, body, timeout=120):
    request = urllib.request.Request(
        f"http://127.0.0.1:{port}/api/v1/editor/control",
        data=json.dumps(body).encode(),
        headers={"Content-Type": "application/json", "X-Yaze-Control": "1"},
        method="POST",
    )
    # Ignore HTTP proxy environment variables for the local editor channel.
    opener = urllib.request.build_opener(urllib.request.ProxyHandler({}))
    try:
        response = opener.open(request, timeout=timeout)
    except urllib.error.HTTPError as error:
        response = error
    with response:
        result = json.load(response)
    if result.get("protocol") != PROTOCOL:
        raise RuntimeError("Endpoint is not the guarded Yaze editor interface")
    return result


def connect(port, launch, executable):
    try:
        return command(port, {"command": "status"}, timeout=3)
    except urllib.error.URLError:
        if not launch:
            raise RuntimeError("Editor control is unavailable. Start Yaze with "
                               "--editor_control=true or use --launch after closing it.")
    running = subprocess.run(["pgrep", "-x", "yaze"], capture_output=True,
                             text=True, check=False)
    if running.returncode == 0:
        raise RuntimeError("Yaze is already running without editor control. "
                           "Preserve its work and restart it with --editor_control=true; "
                           "this client will not close it or start a duplicate.")
    if not executable.is_file():
        raise RuntimeError(f"Yaze executable not found: {executable}")
    process = subprocess.Popen(
        [str(executable), "--editor_control=true", f"--api_port={port}"],
        stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
        start_new_session=True,
    )
    deadline = time.monotonic() + 30
    while time.monotonic() < deadline:
        if process.poll() is not None:
            raise RuntimeError("Yaze exited before the editor API became ready")
        try:
            result = command(port, {"command": "status"}, timeout=3)
            if result.get("status") != "ok" or not result.get("state"):
                time.sleep(0.25)
                continue
            if result["state"].get("pid") != process.pid:
                raise RuntimeError("The responding editor is not the app just launched")
            return result
        except (urllib.error.URLError, TimeoutError):
            time.sleep(0.25)
    raise RuntimeError("Yaze started, but editor control did not become ready; "
                       "the app was left running")


def main():
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
VALID_EDITORS = {
    "dungeon": "Dungeon",
    "overworld": "Overworld",
    "graphics": "Graphics",
    "sprite": "Sprite",
    "palette": "Palette",
    "music": "Music",
    "message": "Message",
    "planning": "Planning",
    "agent": "Agent",
    "oracle": "Oracle",
}


def parse_int_auto(value):
    return int(value, 0)


def build_review_publish_payload(args):
    payload = {}
    if getattr(args, "card_json", None):
        raw = json.loads(args.card_json.read_text(encoding="utf-8"))
        if not isinstance(raw, dict):
            raise ValueError("--card-json must decode to a JSON object")
        payload.update(raw)
    if getattr(args, "id", None):
        payload["id"] = args.id
    if getattr(args, "title", None):
        payload["title"] = args.title
    if getattr(args, "agent", None):
        payload["agent"] = args.agent
    if getattr(args, "summary", None) is not None:
        payload["summary"] = args.summary
    if getattr(args, "room_id", None) is not None:
        if args.room_id < 0 or args.room_id > 511:
            raise ValueError(f"room_id ({args.room_id}) must be in 0..511")
        payload["room_id"] = args.room_id
    if getattr(args, "map_id", None) is not None:
        if args.map_id < 0 or args.map_id > 0xBF:
            raise ValueError(f"map_id ({args.map_id}) must be in 0..0xBF")
        payload["map_id"] = args.map_id
    has_x = getattr(args, "tile_x", None) is not None
    has_y = getattr(args, "tile_y", None) is not None
    if has_x != has_y:
        raise ValueError("--tile-x and --tile-y must be provided together")
    if has_x:
        if payload.get("map_id") is None:
            raise ValueError("--tile-x and --tile-y require --map-id")
        if not (0 <= args.tile_x <= 63 and 0 <= args.tile_y <= 63):
            raise ValueError("tile_x and tile_y must be in 0..63")
        payload["tile_x"] = args.tile_x
        payload["tile_y"] = args.tile_y
    if getattr(args, "kit_id", None):
        payload["kit_id"] = args.kit_id
    if getattr(args, "profile_id", None) is not None:
        if not (0 <= args.profile_id <= 255):
            raise ValueError("profile_id must be in 0..255")
        payload["profile_id"] = args.profile_id
    if getattr(args, "sheet_id", None) is not None:
        if not (0 <= args.sheet_id <= 254):
            raise ValueError("sheet_id must be in 0..254")
        payload["sheet_id"] = args.sheet_id
    if getattr(args, "asset_id", None):
        payload["asset_id"] = args.asset_id
    if getattr(args, "page", None) is not None:
        if not (0 <= args.page <= 255):
            raise ValueError("page must be in 0..255")
        payload["page"] = args.page
    if getattr(args, "sprite_id", None) is not None:
        if not (0 <= args.sprite_id <= 255):
            raise ValueError("sprite_id must be in 0..255")
        payload["sprite_id"] = args.sprite_id
    if getattr(args, "proposal_path", None):
        payload["proposal_path"] = str(args.proposal_path)
    if getattr(args, "editor", None):
        payload["editor"] = args.editor
    if getattr(args, "panel", None):
        payload["panel"] = args.panel
    if getattr(args, "screenshot", None):
        existing = list(payload.get("screenshot_paths", []))
        existing.extend(str(p) for p in args.screenshot)
        payload["screenshot_paths"] = existing
    if getattr(args, "action_json", None):
        actions = list(payload.get("actions", []))
        for item in args.action_json:
            parsed = json.loads(item)
            if not isinstance(parsed, dict):
                raise ValueError("--action must decode to a JSON object")
            actions.append(parsed)
        payload["actions"] = actions
    if not str(payload.get("title", "")).strip():
        raise ValueError("review-publish requires --title (or title in --card-json)")
    payload["command"] = "review.publish"
    if getattr(args, "no_open", False):
        payload["open_showcase"] = False
    return payload


def build_control_operation(args):
    if args.action == "editor-switch":
        normalized = VALID_EDITORS.get(args.editor.strip().lower())
        if not normalized:
            raise ValueError(
                f"Unknown editor '{args.editor}'; expected one of: {', '.join(VALID_EDITORS.values())}"
            )
        return {"command": "editor.switch", "editor": normalized}
    if args.action == "panel-open":
        panel = args.panel.strip()
        if not panel:
            raise ValueError("panel-open requires a non-empty panel ID")
        return {"command": "panel.open", "panel": panel, "focus": bool(args.focus)}
    if args.action == "overworld-select":
        if not (0 <= args.map_id <= 0xBF):
            raise ValueError(f"map_id ({args.map_id}) must be in 0..0xBF")
        has_x = args.tile_x is not None
        has_y = args.tile_y is not None
        if has_x != has_y:
            raise ValueError("--tile-x and --tile-y must be provided together")
        body = {"command": "overworld.select", "map_id": args.map_id}
        if has_x:
            if not (0 <= args.tile_x <= 63 and 0 <= args.tile_y <= 63):
                raise ValueError("tile_x and tile_y must be in 0..63")
            body["tile_x"] = args.tile_x
            body["tile_y"] = args.tile_y
        return body
    if args.action == "graphics-select":
        if args.sheet_id is not None and args.asset_id is not None:
            raise ValueError("Specify either --sheet-id or --asset-id, not both")
        if args.sheet_id is None and args.asset_id is None:
            raise ValueError("graphics-select requires --sheet-id or --asset-id")
        body = {"command": "graphics.select"}
        if args.sheet_id is not None:
            if not (0 <= args.sheet_id <= 254):
                raise ValueError("sheet_id must be in 0..254")
            body["sheet_id"] = args.sheet_id
        else:
            asset = args.asset_id.strip()
            if not asset:
                raise ValueError("--asset-id must not be empty")
            body["asset_id"] = asset
        if args.page is not None:
            if not (0 <= args.page <= 255):
                raise ValueError("page must be in 0..255")
            body["page"] = args.page
        return body
    if args.action == "sprite-select":
        if not (0 <= args.sprite_id <= 255):
            raise ValueError("sprite_id must be in 0..255")
        field = "actor_id" if args.actor else "sprite_id"
        return {"command": "sprite.select", field: args.sprite_id}
    if args.action == "wall-kit-preview":
        if args.room_id < 0 or args.room_id > 511:
            raise ValueError("room_id must be in 0..511")
        if args.profile_id is not None and not (0 <= args.profile_id <= 255):
            raise ValueError("profile_id must be in 0..255")
        kit = args.kit_id.strip() if args.kit_id is not None else ""
        if not args.clear and not kit and args.profile_id is None:
            raise ValueError(
                "wall-kit-preview requires --clear, --kit-id, or --profile-id"
            )
        body = {"command": "wall_kit.preview", "room_id": args.room_id}
        if kit:
            body["kit_id"] = kit
        if args.profile_id is not None:
            body["profile_id"] = args.profile_id
        if args.clear:
            body["clear"] = True
        return body
    if args.action == "review-publish":
        return build_review_publish_payload(args)
    if args.action == "review-list":
        return {"command": "review.list"}
    if args.action == "review-dismiss":
        card_id = args.id.strip()
        if not card_id:
            raise ValueError("review-dismiss requires a non-empty card id")
        return {"command": "review.dismiss", "id": card_id}
    return None


def main():
    parser = argparse.ArgumentParser(description="Control a running Yaze editor")
    parser.add_argument("--port", type=int, default=8080)
    parser.add_argument("--launch", action="store_true")
    parser.add_argument("--executable", type=Path,
                        default=Path("/Applications/yaze.app/Contents/MacOS/yaze"))
    sub = parser.add_subparsers(dest="action", required=True)
    sub.add_parser("status")
    project = sub.add_parser("project-open")
    project.add_argument("path", type=Path)
    project.add_argument("--room", type=parse_int_auto)
    swap = sub.add_parser("project-rom-swap")
    swap.add_argument("path", type=Path)
    swap.add_argument("--sha256", required=True)
    swap.add_argument("--expected-state", type=Path, required=True,
                      help="Saved status JSON containing the expected editor identity")
    save = sub.add_parser("project-save", help="Save pending changes in the identified session")
    save.add_argument("--expected-state", type=Path, required=True,
                      help="Status receipt for the project being saved")
    room = sub.add_parser("dungeon-select")
    room.add_argument("room", type=parse_int_auto)
    view = sub.add_parser("workspace-view-open",
                          help="Open a map, room, or sheet in the active project")
    view.add_argument("kind", choices=("map", "room", "sheet"))
    view.add_argument("id", type=parse_int_auto)
    view.add_argument("--placement", choices=("docked", "detached"), default="docked")
    view.add_argument("--focus", action="store_true",
                      help="Focus the view after opening it")
    view.add_argument("--expected-state", type=Path, required=True,
                      help="Saved status JSON containing the expected editor identity")
    proposal = sub.add_parser("proposal-load")
    proposal.add_argument("path", type=Path)
    offer = sub.add_parser("proposal-offer",
                           help="Offer a live overworld proposal from a draft")
    offer.add_argument("path", type=Path, help="Draft JSON")
    offer.add_argument("--out-dir", type=Path, required=True,
                       help="Folder that receives <id>/proposal.json and feedback-<id>.json")
    panel = sub.add_parser("panel-hide")
    panel.add_argument("panel")
    panel_open = sub.add_parser("panel-open",
                                help="Open a registered panel ID (and optionally focus it)")
    panel_open.add_argument("panel")
    panel_open.add_argument("--focus", action="store_true")

    editor_sw = sub.add_parser("editor-switch",
                               help="Switch active editor/workspace view")
    editor_sw.add_argument("editor")

    ow_sel = sub.add_parser("overworld-select",
                            help="Jump to an overworld map (0..0xBF) or Tile16")
    ow_sel.add_argument("map_id", type=parse_int_auto)
    ow_sel.add_argument("--tile-x", type=parse_int_auto, default=None)
    ow_sel.add_argument("--tile-y", type=parse_int_auto, default=None)

    gfx_sel = sub.add_parser("graphics-select",
                             help="Open a graphics sheet or custom gfx asset")
    gfx_sel.add_argument("--sheet-id", type=parse_int_auto, default=None)
    gfx_sel.add_argument("--asset-id", default=None)
    gfx_sel.add_argument("--page", type=parse_int_auto, default=None)

    spr_sel = sub.add_parser("sprite-select",
                             help="Select a sprite/actor ID (0..255) in Sprite Editor")
    spr_sel.add_argument("sprite_id", type=parse_int_auto)
    spr_sel.add_argument("--actor", action="store_true",
                         help="Send ID as actor_id field")

    wk_prev = sub.add_parser("wall-kit-preview",
                             help="Read-only live wall-kit auditioning on a room")
    wk_prev.add_argument("room_id", type=parse_int_auto)
    wk_prev.add_argument("--kit-id", default=None)
    wk_prev.add_argument("--profile-id", type=parse_int_auto, default=None)
    wk_prev.add_argument("--clear", action="store_true")

    rev_pub = sub.add_parser("review-publish",
                             help="Publish a live interactive review card to Yaze Showcase")
    rev_pub.add_argument("--card-json", type=Path, default=None)
    rev_pub.add_argument("--id", default=None)
    rev_pub.add_argument("--title", default=None)
    rev_pub.add_argument("--agent", default=None)
    rev_pub.add_argument("--summary", default=None)
    rev_pub.add_argument("--room-id", type=parse_int_auto, default=None)
    rev_pub.add_argument("--map-id", type=parse_int_auto, default=None)
    rev_pub.add_argument("--tile-x", type=parse_int_auto, default=None)
    rev_pub.add_argument("--tile-y", type=parse_int_auto, default=None)
    rev_pub.add_argument("--kit-id", default=None)
    rev_pub.add_argument("--profile-id", type=parse_int_auto, default=None)
    rev_pub.add_argument("--sheet-id", type=parse_int_auto, default=None)
    rev_pub.add_argument("--asset-id", default=None)
    rev_pub.add_argument("--page", type=parse_int_auto, default=None)
    rev_pub.add_argument("--sprite-id", type=parse_int_auto, default=None)
    rev_pub.add_argument("--proposal-path", type=Path, default=None)
    rev_pub.add_argument("--editor", default=None)
    rev_pub.add_argument("--panel", default=None)
    rev_pub.add_argument("--screenshot", action="append", default=[])
    rev_pub.add_argument("--action", dest="action_json", action="append", default=[])
    rev_pub.add_argument("--no-open", action="store_true")

    sub.add_parser("review-list",
                   help="List active review cards from .workspace/reviews")
    rev_dis = sub.add_parser("review-dismiss",
                             help="Dismiss a review card by ID")
    rev_dis.add_argument("id")

    board = sub.add_parser("board-write",
                           help="Write a review board for the Agent editor (offline)")
    board.add_argument("path", type=Path, help="Board draft JSON")
    board.add_argument("--boards-dir", type=Path, default=None,
                       help="Default: $YAZE_APP_DATA_DIR/review_boards or ~/.yaze/review_boards")
    args = parser.parse_args()
    try:
        if args.action == "board-write":
            result = write_board(board_draft(args.path),
                                 args.boards_dir or default_boards_dir())
            print(json.dumps(result, indent=2))
            return 0
        pending_control = build_control_operation(args)
        swap_body = (swap_request(args.path, args.sha256, args.expected_state)
                     if args.action == "project-rom-swap" else None)
        view_identity = (read_expected_identity(args.expected_state)
                         if args.action == "workspace-view-open" else None)
        draft = (proposal_draft(args.path)
                 if args.action == "proposal-offer" else None)
        status = connect(args.port, args.launch, args.executable)
        if status.get("status") != "ok":
            print(json.dumps(status, indent=2))
            return 1
        commands = status.get("capabilities", {}).get("commands")
        if swap_body and "project.rom.swap" not in (commands or []):
            raise RuntimeError("This editor does not support guarded project.rom.swap")
        if args.action == "project-save":
            if "project.save" not in (commands or []):
                raise RuntimeError("This editor does not support project.save")
            result = command(args.port, {"command": "project.save",
                                         "expected": read_expected_identity(args.expected_state)})
            print(json.dumps(result, indent=2))
            return 0 if result.get("status") == "ok" else 1
        if args.action == "workspace-view-open":
            if "workspace.view.open" not in (commands or []):
                raise RuntimeError("This editor does not support native workspace views")
            result = command(args.port, {"command": "workspace.view.open",
                                         "kind": args.kind, "id": args.id,
                                         "placement": args.placement, "focus": args.focus,
                                         "expected": view_identity})
            print(json.dumps(result, indent=2))
            return 0 if result.get("status") == "ok" else 1
        if args.action == "proposal-offer":
            if not {"overworld.cells.read", "proposal.offer"} <= set(commands or []):
                raise RuntimeError("This editor does not support live proposals")
            result = offer_proposal(args.port, draft, args.out_dir)
            print(json.dumps(result, indent=2))
            return 0 if result.get("status") == "ok" else 1
        operations = []
        if pending_control is not None:
            if commands is not None and pending_control["command"] not in commands:
                raise RuntimeError(
                    f"This editor does not support {pending_control['command']}"
                )
            operations.append(pending_control)
        elif args.action != "status":
            body = swap_body or {"command": args.action.replace("-", ".")}
            if hasattr(args, "path"):
                body["path"] = str(args.path.expanduser().resolve())
            if args.action == "dungeon-select":
                body["room"] = args.room
            if args.action == "panel-hide":
                body["panel"] = args.panel
            operations.append(body)
        if args.action == "project-open" and args.room is not None:
            operations.append({"command": "dungeon.select", "room": args.room})
        results = []
        for operation in operations:
            status = command(args.port, operation)
            results.append(status)
            if status.get("status") != "ok":
                break
        output = status if len(results) < 2 else {"steps": results, **status}
        print(json.dumps(output, indent=2))
        return 0 if status.get("status") == "ok" else 1
    except (RuntimeError, OSError, ValueError) as error:
        print(json.dumps({"status": "error", "error": str(error)}), file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
