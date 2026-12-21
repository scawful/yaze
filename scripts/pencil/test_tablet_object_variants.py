"""Generate synthetic native room traces and verify the adapter before Swift reads them."""
import base64
import copy
import hashlib
import json
from pathlib import Path
import sys
import tempfile

import tablet_object_variants as v


def reject(fn):
    try:
        fn()
    except ValueError:
        return
    raise AssertionError("invalid descriptor accepted")


def b64(data):
    return base64.b64encode(data).decode()


def emit(ident, animated, custom=False):
    key = dict(kind="room", version="a"*64, id=ident, variant=-1)
    obj = dict(index=0, id=247, name="fixture", x=1, y=2)
    raw = dict(object_id="0xF7", name="fixture", stream_index=0, x=1, y=2, size=2,
               name_source="vanilla_object_catalog", is_expanded=custom, coordinate_space="room_tile8")
    if custom:
        raw.update(expanded_id="0x002", expanded_slug="fixture.arch", name_source="expanded_object_catalog",
                   param=2, expanded_flags=0, compiled_in_rom=True)
    catalog = v.catalog(dict(objects=[raw]), {})
    entry = catalog["entries"][0]
    assert entry["expanded"] == custom
    data = bytearray(4096)
    for i in range(3):
        data[i*1024] = i+1
    sheet = dict(indices=b64(data), fingerprint=hashlib.sha256(data).hexdigest(), limit=7)
    renders = []
    for n in range(3 if animated else 1):
        pages, cells, uses = [], [], []
        words = bytearray([255]*16384)
        for i in range(3):
            tile = n*16
            row = 2 if i < 2 else 3
            if i != 1:
                pages.append(dict(frame=n if animated else None, backing=0, sheet=19, slot=7 if animated else 2,
                                  window="Global", colors=[0]+[n*100+row*16+j for j in range(1,16)],
                                  row=row, image="AQ==", upper=[]))
                uses.append(dict(page=len(pages)-1, tiles=[tile]))
            x, y, layer = 1+i%2, 2, i//2
            cells.append(dict(x=x, y=y, layer=layer, page=len(pages)-1, tile=tile, flip=i%2))
            offset = (y*64+x)*4+layer*2
            value = (448 if animated else 128) | row << 10 | (i%2) << 14
            words[offset:offset+2] = value.to_bytes(2,"little")
        renders.append(dict(palette=1, merge=0, assembly=[cells], placements=[uses], pages=pages,
                            sheets=[dict(sheet)], finalWords=b64(words)))
    source = v.descriptor(key, entry, renders)
    covered = copy.deepcopy(renders[0])
    covered["assembly"].append([covered["assembly"][0][0]])
    assert v.frame(covered, 0, 0)[1]["priorities"][0] is None
    if animated:
        reject(lambda: v.descriptor(key, entry, renders[:1]))
        bad = copy.deepcopy(renders)
        bad[1]["pages"][0]["frame"] = 2
        reject(lambda: v.descriptor(key, entry, bad))
        bad = copy.deepcopy(renders)
        bad[2]["sheets"][0]["fingerprint"] = "b"*64
        reject(lambda: v.descriptor(key, entry, bad))
    if custom:
        extra = dict(room=key, index=0, source=source["source"], maskObject="Mask pedestal",
                     formCondition="Illustrative form", customAsset="fixture")
        reject(lambda: v.descriptor(key, entry, renders, [dict(extra, source="stale")]))
        if not animated:
            duplicate = copy.deepcopy(source["frames"][0])
            duplicate.update(number=1, tiles=[16]*3)
            extra["customFrames"] = [source["frames"][0], duplicate]
        extra["sequence"] = [dict(frame=1, milliseconds=120), dict(frame=0, milliseconds=80)]
        source = v.descriptor(key, entry, renders, [extra])
    packet = dict(key, objects=[obj], image="AQ==", entrances=[], slots=[19], blockset=2, art=renders[0])
    print(json.dumps(dict(packet=packet, source=source, catalog=catalog)))

    class Sync:
        class Conflict(Exception):
            pass

        @staticmethod
        def prepare_native(tmp, home, root, rom, config):
            return root / "rom"

        @staticmethod
        def run_native(tmp, src, *args):
            if args[0] == "dungeon-describe-room":
                return dict(room_id=ident, objects=[raw])
            if args[0] == "dungeon-list-expanded-objects":
                return dict(objects=[])
            n = int(args[-1].split("=")[1])
            return dict(animated_frame=n, object_art=dict(placements=[dict(cells=cells)]))

        @staticmethod
        def library_preview(inspect, path, kind, page, variant):
            result = inspect("dungeon-render")
            return dict(art=renders[result["animated_frame"]])

    with tempfile.TemporaryDirectory() as tmp:
        home = Path(tmp)
        (home / "rom").write_bytes(b"fixture")
        (home / "project.yaze").write_bytes(b"fixture")
        if custom:
            (home / "art").mkdir()
            (home / "art/object-variants.json").write_text(json.dumps([extra]))
        args = (Sync, home, home, b"fixture", b"fixture", {}, key["version"], 1)
        assert v.route(*args, dict(room=key))["catalog"] == catalog
        assert v.route(*args, dict(room=key,index=0))["descriptor"] == source


emit(1, False)
emit(2, True)
emit(3, False, True)
emit(4, True, True)
if len(sys.argv) > 1:
    total = animated = known = 0
    for path in sorted(Path(sys.argv[1]).glob("packet-*.json")):
        packet = json.loads(path.read_bytes())
        art = packet["art"]
        for i, cells in enumerate(art["assembly"]):
            if not cells:
                continue
            bindings, sample = v.frame(art, i, 0)
            total += 1
            animated += any(b["dma"] for b in bindings)
            known += sum(x is not None for x in sample["priorities"])
    assert total > 0 and 0 < animated < total
    print("Derived traces", total, "DMA placements", animated, "matching final words", known, file=sys.stderr)
