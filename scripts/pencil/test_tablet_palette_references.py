"""Synthetic Mac reader and dry-run tests. Optional derived room for local preview only."""
import copy
import json
from pathlib import Path
import sys
import tempfile

import tablet_palette as pal


def refused(operation):
    try:
        operation()
    except ValueError:
        return
    raise AssertionError("invalid reference accepted")


version = "a"*64
rows = [dict(id=i, colors=list(range(16)), addresses=[""]*16) for i in range(8)]
for page in (0, 64, 148, 191):
    doc = dict(map=hex(page), palette_rows=rows, world="test", parent_area="parent",
               area_palette="set", main_palette="main")
    packet = pal.playable(version, page, doc)
    assert packet["target"]["key"] == f"playable-{page}"
refused(lambda: pal.playable(version, 192, doc))
targets = []
for kind, page, source, background, weather in [
        ("relocated", 148, 148, False, False), ("relocated", 148, 148, True, False),
        ("relocated", 5, 148, True, False), ("relocated", 5, 148, True, True),
        ("relocated", 5, 148, False, True), ("legacy", 5, 148, False, False),
        ("legacy", 5, 148, True, False), ("minish", 192, 192, False, False),
        ("minish", 207, 207, False, False), ("sprite", 5, 148, False, False),
        ("oracle", 5, 148, False, False)]:
    key = f"{kind}-{page}-{source}-" + ("weather" if weather else "normal")
    key += "-background" if background else ""
    target = dict(kind=kind, key=key, page=page, source=source, background=background,
                  weather=weather, source_sha256="b"*64, world="host", detail="explicit")
    entry = dict(version=version, target=target, rows=rows, uses=["example"])
    targets.append(entry)
    assert pal.bound(version, key, targets)["target"] == target
    refused(lambda: pal.bound(version, key, targets+[entry]))
    if kind in ("minish", "legacy", "relocated"):
        bad = copy.deepcopy(entry)
        bad["target"]["background"] = not background
        refused(lambda: pal.bound(version, key, [bad]))
assert len({pal.bound(version, t["target"]["key"], targets)["fingerprint"] for t in targets}) == 11

room = dict(palette=7, art=dict(palette=3, sheets=["synthetic"], assembly=[[1]],
                               pages=[dict(row=i, colors=list(range(16))) for i in (2, 3)]))
bank = dict(scope="shared_global_dungeon_palette", room_id="0x001", palette_set_id="0x07",
            resolved_palette_index=3, affected_room_count=2, affected_rooms=["0x001", "0x002"],
            colors=[dict(index=i, snes_color=hex(i%15+1)) for i in range(90)])
bank["colors"][16]["snes_color"] = "0x3333"
ref = pal.dungeon(version, dict(id=1, variant=-1), room, bank)
change = dict(row=2, ink=1, before=1, after=155, fingerprint=ref["fingerprint"],
              sourceHash=ref["target"]["source_sha256"])
assert pal.checked_proposal(ref, change) == 0
for bad in (dict(row=0), dict(ink=0), dict(row=3, ink=2, before=2), dict(after=32768),
            dict(before=2), dict(sourceHash="d"*64), dict(fingerprint="f"*64)):
    refused(lambda: pal.checked_proposal(ref, {**change, **bad}))


def inspect(*args):
    assert args[0] == "dungeon-set-palette-color" and "--write" not in args
    assert "--expect-palette-set=0x7" in args and "--expect-color=0x0001" in args
    return {"Set Dungeon Palette Color": dict(mode="dry-run", status="dry-run",
            preflight_status="success", color_index=0, room_id="0x001", resolved_palette_index=3,
            old_color="0x0001", new_color="0x009B", palette_set_id="0x07",
            scope=bank["scope"], affected_rooms=bank["affected_rooms"], manifest_write_policy="block")}


with tempfile.TemporaryDirectory() as tmp:
    result = pal.review(Path(tmp), ref, change, inspect)
    path = Path(tmp) / "sync/palette" / (result["receipt"] + ".json")
    saved = json.loads(path.read_bytes())
    expected = copy.deepcopy(ref["rows"])
    expected[0]["colors"][1] = 155
    assert saved["source"] == ref and saved["rows"] == expected
    assert pal.review(Path(tmp), ref, change, inspect) == result
    path.write_bytes(b"changed")
    refused(lambda: pal.review(Path(tmp), ref, change, inspect))

# Exercise the request router with a synthetic native interface. No ROM input.
class Fake:
    class Conflict(Exception):
        pass

    @staticmethod
    def prepare_native(tmp, home, root, rom, config):
        return root / "rom"

    @staticmethod
    def library_preview(reader, work, kind, page, variant):
        return room

    @staticmethod
    def run_native(tmp, src, *args):
        if args[0] == "dungeon-get-palette":
            return {"Dungeon Palette": bank}
        return inspect(*args)


with tempfile.TemporaryDirectory() as tmp:
    home = Path(tmp)
    (home / "project.yaze").write_bytes(b"synthetic project")
    (home / "rom").write_bytes(b"synthetic input")
    (home / "art").mkdir()
    (home / "art/palette-references.json").write_bytes(pal.encode(targets))

    def request(data):
        return pal.route(Fake, home, home, b"synthetic project", b"synthetic input",
                         {}, version, 1, data)

    query = dict(kind="dungeon", page=1, version=version, variant=-1)
    assert request(dict(query=query))["reference"] == ref
    assert request(dict(query=query, change=change))["outcome"] == "review"
    # Any playable map palette can be queried using the paired anchor page.
    other_ow = dict(kind="playable", page=0x2E)
    original_run_native = Fake.run_native
    def run_native_with_ow(tmp, src, *args):
        if args[0] == "overworld-tile16-catalog":
            return dict(doc, map="0x2E")
        return original_run_native(tmp, src, *args)
    Fake.run_native = staticmethod(run_native_with_ow)
    try:
        assert request(dict(query=other_ow))["reference"]["target"]["page"] == 0x2E
        try:
            request(dict(query=dict(kind="playable", page=192)))
            raise AssertionError("out-of-range overworld palette accepted")
        except Fake.Conflict:
            pass
    finally:
        Fake.run_native = staticmethod(original_run_native)
    custom = dict(kind="bound", page=0, key=targets[0]["target"]["key"],
                  version=version, sourceHash="b"*64)
    assert request(dict(query=custom))["reference"]["target"] == targets[0]["target"]
    for invalid in (dict(query={**custom, "sourceHash":"e"*64}),
                    dict(query=custom, change=change), dict(query={**query, "version":"d"*64})):
        try:
            request(invalid)
        except Fake.Conflict:
            continue
        raise AssertionError("stale or custom review accepted")
    assert (home / "rom").read_bytes() == b"synthetic input"

if len(sys.argv) > 1:
    # Pass derived values directly to a host Swift process, never to a repository fixture.
    real = json.loads(Path(sys.argv[1]).read_bytes())
    ref = pal.dungeon(real["version"], real, real)
    assert all(not any(row["addresses"]) for row in ref["rows"])
    print(json.dumps(ref))
else:
    print("PASS 4 playable pages, 9 surface bindings, sprite, Oracle, masked override, stale and cold review")
