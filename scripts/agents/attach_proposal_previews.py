#!/usr/bin/env python3
"""Attach labeled PNGs to an existing Yaze proposal-offer --queue JSON receipt."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import struct
import sys
import tempfile


def publish_file(path, data):
    """Install complete bytes atomically. Identical retries share the file."""
    path.parent.mkdir(parents=True, exist_ok=True)
    fd, name = tempfile.mkstemp(dir=path.parent)
    temp = Path(name)
    try:
        with os.fdopen(fd, "wb") as stream:
            stream.write(data)
        try:
            os.link(temp, path)
        except FileExistsError:
            if path.read_bytes() != data:
                raise ValueError(f"A different preview already exists at {path}")
    finally:
        temp.unlink(missing_ok=True)


def load_image(label, file):
    path = Path(file)
    if not label.strip() or not path.is_file():
        raise ValueError(f"Choose a PNG file and label: {path}")
    with path.open("rb") as stream:
        data = stream.read(12 * 1024 * 1024 + 1)
    if not 32 < len(data) <= 12 * 1024 * 1024:
        raise ValueError(f"Choose a labeled PNG of up to 12 MiB: {path}")
    if data[:8] != b"\x89PNG\r\n\x1a\n" or data[12:16] != b"IHDR":
        raise ValueError(f"Expected a PNG: {path}")
    width, height = struct.unpack(">II", data[16:24])
    if not (0 < width <= 4096 and 0 < height <= 4096 and width * height <= 12000000):
        raise ValueError(f"Unsupported preview dimensions {width}x{height}: {path}")
    digest = hashlib.sha256(data).hexdigest()
    return {"file": f"media/{digest}.png", "sha256": digest, "label": label}, data


def attach(receipt, images):
    revision = receipt["sha256"]
    if receipt.get("queued") is not True or not re.fullmatch("[0-9a-f]{64}", revision):
        raise ValueError("Expected a successful proposal-offer --queue JSON receipt")
    if not 1 <= len(images) <= 32:
        raise ValueError("Supply between one and 32 labeled images")
    queue = Path(receipt["proposals_dir"]).resolve(strict=True)
    entries = json.loads((queue / "proposal-queue.json").read_text())["entries"]
    if not any(e.get("kind") == receipt["kind"] and e.get("id") == receipt["id"] and
               e.get("revision_sha256") == revision for e in entries):
        raise ValueError("The queue no longer contains this proposal revision")
    dest = queue / "previews"
    pages = []
    for label, file in images:
        page, data = load_image(label, file)
        publish_file(dest / page["file"], data)
        pages.append(page)
    manifest = {"schema": "yaze.proposal-preview.v1", "revision_sha256": revision,
                "images": pages}
    path = dest / f"{revision}.json"
    publish_file(path, (json.dumps(manifest, indent=2) + "\n").encode("utf-8"))
    return path


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--receipt", type=argparse.FileType("r"), default=sys.stdin,
                        help="JSON offer receipt, defaults to standard input")
    parser.add_argument("--image", action="append", nargs=2, required=True,
                        metavar=("LABEL", "PNG"))
    args = parser.parse_args()
    try:
        print(attach(json.load(args.receipt), args.image))
    except (KeyError, OSError, ValueError, TypeError) as error:
        parser.exit(1, f"Cannot attach previews: {error}\n")
