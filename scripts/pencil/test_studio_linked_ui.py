"""Drive the iOS Studio controls against a private, headless Mac Yaze session.

Uses only a fresh simulator and a disposable editor copy. Test catalog and
room pixels come from studio_ui_fixture. Session validation, navigation, PNG
delivery, receipt persistence and TLS run through the shipping handlers.
"""
import argparse
import base64
import json
import os
import shutil
from pathlib import Path
import subprocess
import tempfile
import threading
from unittest.mock import patch

from PIL import Image

from studio_test_host import configure
from studio_ui_fixture import make_project, BASE
from tablet_sprite_studio import SWATCHES
from test_studio_desktop import editor_session
import studio_link
import world_host
import world_sync


class LocalHost(world_host.Server):
    # If another service uses this loopback address, fail before launching a test.
    allow_reuse_address = False
    allow_reuse_port = False


def drive(home, server, derived, device, version, mode, environment):
    config = home/"fixture.json"
    config.write_text(json.dumps(dict(version=version, link=dict(world_host.pair, host="127.0.0.1"))))
    worker = threading.Thread(target=server.serve_forever, daemon=True)
    worker.start()
    try:
        subprocess.run(["bash",Path(__file__).with_name("test_studio_ui.sh"),derived,device,mode],
                       env=dict(environment,YAZE_STUDIO_FIXTURE=str(config)), check=True)
    finally:
        server.shutdown()
        worker.join()


def bound_project(home, server, derived, executable, project, device, renderer, preview):
    """Exercise the real project reader, renderer and both review writers.

    The portable fixture must contain the $065 test room and global sheet
    $8E. Its version and room stream are checked again after the UI closes.
    """
    configure(home)
    environment = os.environ.copy()
    tool = home / ".local/yaze/daily/current/z3ed"
    tool.parent.mkdir(parents=True)
    shutil.copyfile(renderer,tool)
    tool.chmod(0o700)
    (home/"art").mkdir()
    shutil.copyfile(preview,home/"art/world.yaze")
    (home/"Oracle").mkdir()
    (home/"Oracle/97.json").write_text(json.dumps(dict(base=BASE)))
    with editor_session(home,executable,project) as version, patch.dict(
            os.environ, HOME=str(home), YAZE_PENCIL_ROOM_Z3ED=str(tool)):
        drive(home, server, derived, device, version, "paired", environment)
        state = studio_link.control(dict(command="status"))["state"]
        views = studio_link.workspace_items(state, version)
        assert {("room",101),("sheet",142)} <= {(key["kind"],key["id"]) for key in views}
        records = sorted((home/"sync/editor-review").glob("*/review.json"))
        assert len(records) == 2
        seen = set()
        for path in records:
            assert path.with_name("preview.png").is_file()
            receipt = json.loads(path.read_bytes())
            key = receipt["key"]
            seen.add((key["kind"],key["id"],key["variant"]))
            assert key["version"] == version and receipt["schema"] == "yaze.ipad.editor_review.v1"
            saved = json.loads((home/"sync/library"/f"{key['kind']}-{key['id']}-{key['variant']}.json").read_bytes())
            if key["kind"] == "room":
                before,after = receipt["original"],receipt["rows"]
                assert saved["roomBinding"] == 2 and len(before) == len(after) == len(saved["objects"])
                assert [i for i,row in enumerate(after) if row != before[i]] == [96]
                assert before[96][3] == 24 and after[96][3] == 30 and before[96][4:] == after[96][4:]
            else:
                before,after = [base64.b64decode(receipt[field]) for field in ("original","pixels")]
                assert saved["sheetDigest"] == world_sync.digest(before)
                changed = [b for a,b in zip(before,after) if a != b]
                assert len(before) == len(after) == 4096 and set(changed) == {3,6}
        assert seen == {("room",101,-1),("sheet",142,0)}
    print("Verified both desktop selections and rendered proposals for the bound room and sheet.")


def run(home, server, derived, executable, rom, device):
    configure(home)
    with editor_session(home, executable, rom) as version:
        make_project(home, version=version)
        library = home/"Yaze/Overworld"/BASE/"Library"
        (home/"Oracle").mkdir()
        (home/"Oracle/97.json").write_bytes((home/"YazePencil/Oracle/97.json").read_bytes())
        source = json.loads((library/version/"sprites-0-0.json").read_bytes())["directory"][1]
        drawing = source["drawing"]
        raw = base64.b64decode(drawing["indices"])
        colors = b"".join(c.to_bytes(3, "big") for c in drawing["colors"])
        code = home/"Studio.yazeproj/compiler-source"
        roster = code/"Data/npcs/npc_roster.json"
        roster.parent.mkdir(parents=True)
        roster.write_text(json.dumps(dict(format="oracle_npc_roster_v1", npcs=[
            dict(sprite_id="$30", subtype=2, editable_png=source["asset"], label=source["name"])])))
        asset = code/source["asset"]
        asset.parent.mkdir(parents=True)
        image = Image.frombytes("P", (128, 40), raw + SWATCHES)
        image.putpalette(colors)
        image.save(asset, transparency=0)
        original = asset.read_bytes()

        fetched = set()

        def provide_fixture(home, root, project, rom, config, revision, area, request):
            assert revision == version and area == 97
            kind, ident, variant = (request[key] for key in ("kind", "id", "variant"))
            fetched.add((kind, ident, variant))
            if (kind, ident, variant) == ("dialogue",0,0):
                return dict(kind=kind, id=ident, variant=variant, area=area, version=version, staged=0,
                            messages=[dict(id=1,bank="Test",text="Lantern")],
                            spriteLinks=[], chestLinks=[], dialogueRevision=version)
            assert (kind, ident, variant) in (
                ("catalog",0,0), ("sprites",0,0), ("room",75,-1), ("sheet",142,0), ("spriteArt",142,-1))
            folder = library if kind == "catalog" else library/version
            data = json.loads((folder/f"{kind}-{ident}-{variant}.json").read_bytes())
            return dict(data,area=area,staged=0)

        selected = []
        navigate = studio_link.desktop

        def observe(*args):
            reply = navigate(*args)
            if "opened" in reply:
                selected.append((reply["opened"]["kind"],reply["opened"]["id"]))
            return reply

        with patch.object(world_sync, "library_reply", provide_fixture), patch.object(studio_link, "desktop", observe):
            drive(home, server, derived, device, version, "linked", os.environ)
        assert {("catalog",0,0), ("room",75,-1), ("sheet",142,0), ("sprites",0,0)} <= fetched, fetched
        assert selected == [("room",75),("sheet",142)], selected
        assert asset.read_bytes() == original
        drafts = list((home/"sync/editor-review").glob("*/review.json"))
        assert len(drafts) == 2
        seen = set()
        for path in drafts:
            assert path.with_name("preview.png").is_file()
            packet = json.loads(path.read_bytes())
            key = packet["key"]
            assert key["version"] == version and packet["schema"] == "yaze.ipad.editor_review.v1"
            seen.add((key["kind"], key["id"], key["variant"]))
            if key["kind"] == "room":
                assert packet["original"][0][3] != packet["rows"][0][3]
                assert packet["original"][1:] == packet["rows"][1:]
            else:
                after = base64.b64decode(packet["pixels"])
                assert len(after) == 4096 and after != base64.b64decode(packet["original"])
                assert 3 in after and 6 in after
        assert seen == {("room",75,-1), ("sheet",142,0)}
        receipts = list((home/"sync/sprite-review").glob("*/editable.png"))
        assert len(receipts) == 1
        receipt = json.loads(receipts[0].with_name("review.json").read_bytes())
        with Image.open(receipts[0]) as result:
            pixels = base64.b64decode(receipt["pixels"])
            assert result.tobytes() == pixels + SWATCHES and pixels != raw
            assert 3 in pixels and 6 in pixels
            assert bytes(result.getpalette()[:48]) == colors and result.info["transparency"] == 0
    print("iOS selected a room and sheet in Mac Yaze, sent placement, sheet and PNG reviews and displayed receipts.")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("derived", type=Path)
    parser.add_argument("executable", type=Path)
    parser.add_argument("rom", type=Path)
    parser.add_argument("--device", default="iPhone-SE-3rd-generation")
    parser.add_argument("--renderer", type=Path, help="Local z3ed with construction metadata")
    parser.add_argument("--preview", type=Path, help="Matching private world.yaze preview settings")
    options = parser.parse_args()
    if options.rom.is_dir() != bool(options.renderer and options.preview):
        parser.error("Use a ROM alone or a disposable portable project with --renderer and --preview")
    with tempfile.TemporaryDirectory() as folder, LocalHost(("127.0.0.1",49719),world_host.Handler) as server:
        args = (Path(folder).resolve(), server, options.derived.resolve(), options.executable.resolve(),
                options.rom.resolve(), options.device)
        if options.rom.is_dir():
            bound_project(*args,options.renderer.resolve(),options.preview.resolve())
        else:
            run(*args)
