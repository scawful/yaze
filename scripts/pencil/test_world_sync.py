"""Offline edits, reconnects and conflicts use synthetic project data."""
import base64
import io
import json
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

from PIL import Image
import world_sync as ws


class WorldSyncTests(unittest.TestCase):
    def test_saved_editor_reviews(self):
        with tempfile.TemporaryDirectory() as tmp:
            home = Path(tmp)
            (home / "world-link.json").write_text(json.dumps(dict(path=tmp, project="test")))
            (home / "Oracle").mkdir()
            (home / "Oracle/0.json").write_text('{"base":"paired"}')
            rom = b"fixture"
            (home / "rom").write_bytes(rom)
            descriptor = ("project_id=test\nrom_filename=rom\nrole=dev\nexpected_hash="
                          + ws.hashlib.sha1(rom).hexdigest()).encode()
            (home / "project.yaze").write_bytes(descriptor)
            version = ws.digest(descriptor + rom)

            def submit(item):
                return ws.sync(home, 0, dict(anchor="paired", editorReview=item))

            key = dict(kind="room", id=75, variant=2, version=version)
            room = dict(key, objects=[dict(id=97, x=1, y=2)], roomBinding=2,
                        image=base64.b64encode(ws.image_data(Image.new("RGB", (512, 512)))).decode())
            draft = dict(key=key, original=[[0, 0, 97, 1, 2, 2]], rows=[[0, 0, 97, 4, 5, 2]])
            with patch.object(ws, "library_reply", return_value=room):
                receipt = submit(draft)
                self.assertEqual(receipt, submit(draft))
                path = home / "sync/editor-review" / receipt["receipt"]
                self.assertEqual(json.loads((path / "review.json").read_bytes())["rows"], draft["rows"])
                self.assertTrue((path / "preview.png").exists())
                for edit in (dict(key=dict(key, version="old")), dict(key=dict(key, variant=3)),
                             dict(original=[[0, 0, 97, 9, 9, 2]]), dict(rows=[[0, 1, 97, 4, 5, 2]])):
                    with self.assertRaises(ws.Conflict):
                        submit(dict(draft, **edit))

            from tablet_sheet_policy import indexed_art
            original = bytes(4096)
            fp = ws.digest(original)
            key = dict(kind="sheet", id=3, variant=0, version=version)
            art = indexed_art({}, original, "global", 3)
            page = art["pages"][0]
            page.update(owner="Shared sheet", reserved=False, clearance=f"{version}/Global/3/{fp}")
            sheet = dict(key, art=art, sheetDigest=fp)
            draft = dict(key=key, fingerprint=fp, pixels=base64.b64encode(bytes([4])*4096).decode())
            with patch.object(ws, "library_reply", return_value=sheet):
                reply = submit(draft)
                self.assertEqual(reply, submit(draft))
                path = home / "sync/editor-review" / reply["receipt"]
                self.assertEqual(json.loads((path / "review.json").read_bytes())["pixels"], draft["pixels"])
                with Image.open(path / "preview.png") as preview:
                    self.assertGreater(preview.getpixel((0, 383)), preview.getpixel((0, 0)))
                for edit in (dict(fingerprint="old"), dict(pixels=""), dict(key=dict(key, variant=1))):
                    with self.assertRaises(ws.Conflict):
                        submit(dict(draft, **edit))
                page["reserved"] = True
                with self.assertRaises(ws.Conflict):
                    submit(draft)
                study = submit(dict(draft, study="Variation A"))
                private = home / "sync/editor-review" / study["receipt"] / "review.json"
                self.assertEqual(json.loads(private.read_bytes())["schema"], "yaze.ipad.study_review.v1")
            self.assertEqual((home / "project.yaze").read_bytes(), descriptor)
            self.assertEqual((home / "rom").read_bytes(), rom)

    def test_room_protocol_compatibility(self):
        with tempfile.TemporaryDirectory() as tmp:
            home = Path(tmp)
            (home / "world-link.json").write_text(json.dumps(dict(path=tmp, project="test")))
            (home / "Oracle").mkdir()
            (home / "Oracle/0.json").write_text('{"base":"paired"}')
            (home / "rom").write_bytes(b"fixture")
            (home / "project.yaze").write_text(
                "project_id=test\nrom_filename=rom\nrole=dev\nexpected_hash="
                + ws.hashlib.sha1(b"fixture").hexdigest())

            def submit(**message):
                return ws.sync(home, 0, dict(anchor="paired", **message))

            def preview(*args):
                return dict(kind="room", roomBinding=2, image="png", art={"assembly": []})

            with patch.object(ws, "library_reply", side_effect=preview):
                self.assertEqual(submit(library={}), dict(kind="room", image="png"))
                self.assertEqual(submit(library={}, roomBinding=1), dict(kind="room", image="png"))
                self.assertEqual(submit(library={}, roomBinding=2), preview())
            with patch.object(ws, "stage_object_art", return_value="review") as stage:
                with self.assertRaises(ws.Conflict):
                    submit(objectArt={})
                stage.assert_not_called()
                self.assertEqual(submit(objectArtV2={}), "review")
                stage.assert_called_once()

    def test_private_room_dependencies(self):
        with tempfile.TemporaryDirectory() as tmp:
            home = Path(tmp).resolve()
            root = home / "project"
            (home / "art").mkdir()
            (home / "art/world.yaze").write_text(
                "[files]\ncode_folder=compiler-source\n[feature_flags]\n")
            config = dict(code_folder="compiler-source", source_spec_sha1="fixture",
                          custom_objects_folder=ws.ROOM_OBJECTS, enable_custom_objects="true")
            project = b"[custom_objects]\nobject_0x31=track.bin\n"
            spec = dict(profiles=[dict(name="prison", kit="castle")],
                        groups=[dict(profile="prison", rooms=["065"])])
            files = {ws.ROOM_OBJECTS + "/track.bin": "track",
                     "compiler-source/Dungeons/Objects/object_handler.asm": "handler",
                     "compiler-source/Data/graphics/dungeon_bg_sheets.json": "{}",
                     "compiler-source/Core/Generated/dungeon_bg_sheets/sheets/bg07.bin": "bg",
                     ws.ROOM_DATA + "wall_profiles/wall_profiles.json": json.dumps(spec),
                     ws.ROOM_DATA + "kits/castle.kit.json": "{}",
                     ws.ROOM_DATA + "mc_kits/doors.json": "{}"}
            for name, content in files.items():
                path = root / name
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_text(content)

            def prepare(descriptor):
                work = Path(tempfile.mkdtemp(dir=home))
                ws.prepare_native(work, home, root, b"fixture", config, descriptor)
                return work

            self.assertFalse((prepare(None) / ws.ROOM_OBJECTS).exists())
            work = prepare(project)
            for name, content in files.items():
                self.assertEqual((work / name).read_text(), content)
            settings = (work / "page.yaze").read_text()
            self.assertIn("enable_custom_objects=true", settings)
            self.assertIn(project.decode(), settings)
            self.assertNotIn(str(root), settings)
            profile = dict(wall_kit_profile=dict(profile_name="prison", kit_name="castle"))
            ws.check_room_profile(work, 0x65, profile)
            ws.check_room_profile(work, 0x36, {})
            with self.assertRaises(ws.Conflict):
                ws.check_room_profile(work, 0x65, {})
            for name in (b"missing.bin", b"../track.bin", b"/tmp/track.bin"):
                with self.assertRaises(ws.Conflict):
                    prepare(project.replace(b"track.bin", name))
            (root / ws.ROOM_DATA / "wall_profiles/wall_profiles.json").unlink()
            with self.assertRaises(ws.Conflict):
                prepare(project)

    def test_castle_sheet_identity(self):
        def room(window, value):
            raster = bytes([value]) * 4096
            sheet = dict(indices=base64.b64encode(raster).decode(), limit=7)
            page = dict(window=window, sheet=8, backing=0, row=2, colors=[0]*16)
            return dict(art=dict(assembly=[[dict(page=0, tile=33)]], pages=[page], sheets=[sheet]))

        def proposal(value):
            change = dict(page=0, tile=33, sheet=8, window="Room override" if value else "Global",
                          fingerprint=ws.digest(bytes([value])*4096),
                          after=base64.b64encode(bytes([3])*64).decode())
            return dict(occurrence=0, changes=[change])

        castle, neighbor = room("Room override", 1), room("Room override", 2)
        for target, value in [(room("Global", 0), 0), (castle, 1), (neighbor, 2)]:
            row, = ws.object_sheet_review(target, proposal(value))
            self.assertEqual(row["window"], "Room override" if value else "Global")
        for target, value in [(castle, 0), (neighbor, 0), (neighbor, 1),
                              (dict(castle, incomplete=True), 1)]:
            with self.assertRaises(ws.Conflict):
                ws.object_sheet_review(target, proposal(value))

    def test_object_sheet_review(self):
        def encoded(data):
            return base64.b64encode(data).decode()

        raw = bytes(4096)
        sheet = dict(indices=encoded(raw), limit=7)
        page = dict(window="Global", sheet=19, backing=0, row=2, colors=[0]*16)
        cell = dict(page=0, tile=36)
        room = dict(art=dict(assembly=[[cell, cell]], pages=[page], sheets=[sheet]))
        change = dict(cell, window="Global", sheet=19, fingerprint=ws.digest(raw), after=encoded(bytes([3])+bytes(63)))

        def review(*changes):
            return ws.object_sheet_review(room, dict(occurrence=0, changes=list(changes)))

        packet, = review(change)
        self.assertEqual(packet["tiles"], [36])
        with Image.open(io.BytesIO(packet["png"])) as image:
            self.assertEqual(image.mode, "P")
            self.assertEqual(image.getpixel((32, 16)), 3)
            self.assertEqual(sum(image.tobytes()), 3)
        for field in ("window", "sheet"):
            with self.assertRaises(ws.Conflict):
                review({k: v for k, v in change.items() if k != field})
        for invalid in [dict(window="Room override"), dict(sheet=8), dict(sheet=True),
                        dict(tile=37), dict(fingerprint="old"), dict(after=encoded(bytes(64))),
                        dict(after=encoded(bytes([8])*64)), dict(after=encoded(bytes(63)))]:
            with self.assertRaises(ws.Conflict):
                review(dict(change, **invalid))
        with self.assertRaises(ws.Conflict):
            review(change, change)

    def test_dialogue_sources_and_chest_identity(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder).resolve()
            source = root / "compiler-source"
            sprites = source / "Sprites"
            sprites.mkdir(parents=True)
            (sprites / "npc.asm").write_text("!SPRID = $22\n%ShowSolicitedMessage($018D)\n"
                                             "; %ShowSolicitedMessage($005C)\n")
            bundle = source / "Data/dialogue/expanded_messages.json"
            bundle.parent.mkdir(parents=True)
            bundle.write_text(json.dumps(dict(format="yaze-message-bundle",
                                              messages=[dict(bank="expanded", id=0, text="Hi")])))
            rom = bytearray(0x50000)
            rom[0x445c1:0x445c4] = bytes([0xB9, 0xDD, 0xC2])
            rom[0x4432f] = 92

            def inspect(cmd, *args):
                if cmd == "message-export-bundle":
                    (root / "messages.json").write_text(json.dumps(
                        dict(messages=[dict(id=0, text=""), dict(id=92, text="Mushroom")])))
                    return {}
                self.assertEqual(cmd, "dungeon-list-chests")
                rows = [dict(index=i, item_id=hex(n), item_name="test",
                             item_name_source="vanilla_receipt")
                        for i, n in enumerate([64, 41, 0x17, 0x80])]
                return {"Dungeon Chests": dict(rooms=[dict(room_id="0x4B", chests=rows)])}

            def fetch():
                return ws.dialogue_library(inspect, root, root, rom, dict(code_folder="compiler-source"))

            data = fetch()
            self.assertEqual([c["message"] for c in data["chestLinks"]], [0, 92, None, None])
            self.assertEqual(data["spriteLinks"], [dict(sprite=34, name="npc", message=397)])
            self.assertEqual(data["messages"][-1]["id"], 397)
            bundle.write_text(bundle.read_text().replace("Hi", "Bye"))
            self.assertNotEqual(fetch()["dialogueRevision"], data["dialogueRevision"])

    def test_grid_validation(self):
        for bad in [[0]*1023, [False]*1024, [-1]*1024, [4096]*1024]:
            with self.assertRaises(ValueError):
                ws.grid(bad)

    def test_layout(self):
        class Decoder:
            @staticmethod
            def _native_table_addresses(rom):
                return 192, {"parent": 0, "area_size": 192}

        rom = bytearray(range(192)) + bytearray(192)
        for parent, code, offsets in [(0, 1, [1, 8, 9]), (66, 2, [1]), (166, 3, [8])]:
            rom[192+parent] = code
            for delta in offsets:
                rom[parent+delta] = parent
        self.assertEqual(ws.world_layout(rom, Decoder), list(rom[:192]))
        for page, code in [(7, 2), (56, 3), (191, 4), (2, 1)]:
            bad = rom.copy()
            bad[192+page] = code
            with self.assertRaises(ws.Conflict):
                ws.world_layout(bad, Decoder)

    def test_entities(self):
        parents = list(range(192))
        parents[1] = parents[8] = parents[9] = 0

        def inspect(cmd, *args):
            if cmd == "overworld-describe-map":
                exits = [dict(room_id=3, x=528, y=528)] if args == ("--screen=0x09",) else []
                return dict(screen_id=args[0].split("=")[1], exits=exits)
            group = cmd.split("-")[-1]
            rows = {
                "sprites": [dict(map_id="0x00", position="(528,528)", sprite_id="0x52",
                                 phase=n, list_index=0, name="default") for n in (0, 2)],
                "items": [dict(map_id="0x01", pixel_pos="(512,0)", item_id="0x02", item_name="Key")],
                "warps": [dict(map_id="0x00", position="(0,512)", type="hole", is_hole=True,
                               entrance_id="0x07", deleted=deleted) for deleted in (True, False)],
            }
            return {"Overworld " + group.title(): {group: rows[group]}}

        pins = ws.area_entities(parents, 9, inspect)
        ws.label_entities(pins, b"[labels_sprite]\n82=Local\n[labels_room]\n0x03=House\n[private]\n82=ignored")
        self.assertEqual([(p["page"], p["phase"], p["name"]) for p in pins],
                         [(9, 0, "Local"), (9, 2, "Local"), (1, None, "Key"),
                          (8, None, ""), (9, None, "House")])
        self.assertEqual((pins[0]["x"], pins[0]["y"]), (16, 16))

    def test_library_selection_and_privacy(self):
        def inspect(cmd, *args):
            if cmd == "dungeon-find":
                return {"Dungeon Find": {"rows": [dict(room="0x001", room_name="Fallback", is_dark=True)]}}
            return {"sheets": [dict(gfx=1, kind="Sheet", pc="private offset")], "rom": "/private/path"}

        labels = b"[labels_room]\n1=House\n[labels_room_group]\n1=Village\n[labels_graphics]\n0x01=Timber\n"
        result = ws.library_catalog(inspect, labels)
        self.assertEqual(result["rooms"], [dict(id=1, name="House", detail="Village · Dark room")])
        self.assertEqual(result["sheets"], [dict(id=1, name="Timber", detail="")])
        self.assertNotIn("private", json.dumps(result))

    def test_unstaged_room(self):
        def unavailable(*args):
            raise ws.subprocess.CalledProcessError(1, [], stderr=b"private path not staged (null header)")
        self.assertEqual(ws.library_preview(unavailable, Path("."), "room", 320, -1),
                         {"unavailable": "unstaged"})

    def test_room_art_placement_binding(self):
        import base64
        import io

        pixels = base64.b64encode(bytes([0, 9]) * 2048).decode()
        slots = [dict(sheet=i, world=3, pixels=pixels) for i in range(10)]
        colors = [0] * 128
        colors[2 * 16 + 9] = 31
        obj = dict(id=14, x=2, y=19)
        objects = [dict(obj, index=i) for i in range(2)]
        trace = [dict(obj, words=[(2 << 10) + 129, (2 << 10) + 131]),
                 dict(obj, words=[0x1b4, 0x1cf])]
        render = dict(animated_frame=1, object_art=dict(
            palette=4, slots=slots, colors=colors, placements=trace))
        result = ws.room_art(render, objects)
        self.assertEqual(result["placements"][0], [dict(page=0, tiles=[1, 3])])
        self.assertEqual(result["placements"][1], [dict(page=1, tiles=[20]), dict(page=2, tiles=[31])])
        page, anim, common = result["pages"]
        self.assertEqual((page["window"], page["slot"], page["row"]), ("Dungeon", 2, 2))
        self.assertEqual((anim["sheet"], common["sheet"]), (8, 9))
        with Image.open(io.BytesIO(base64.b64decode(page["image"]))) as img:
            self.assertEqual(img.getpixel((0, 0))[3], 0)
            self.assertEqual(img.getpixel((1, 0)), (255, 0, 0, 255))
        self.assertIsNone(ws.room_art({}, objects))
        for key, value in (("index", 9), ("id", 1), ("x", 0), ("y", 1)):
            with self.assertRaises(ws.Conflict):
                ws.room_art(render, [dict(objects[0], **{key: value}), objects[1]])
        slots[2]["pixels"] = base64.b64encode(b"short").decode()
        with self.assertRaises(ws.Conflict):
            ws.room_art(render, objects)

    def test_abyss_is_a_separate_render(self):
        with tempfile.TemporaryDirectory() as tmp:
            work = Path(tmp)
            root = work / "compiler-source/Dungeons/Data/abyss_gbc"
            root.mkdir(parents=True)
            report = dict(style="onox", assigned=True, generated=True,
                          sheets_overridden=["0x01"], palette_colors=16)

            def inspect(cmd, *args):
                self.assertEqual(cmd, "dungeon-render")
                self.assertIn("--abyss-gbc", args)
                self.assertFalse(any(a.startswith("--graphics-entrance") for a in args))
                Image.new("RGB", (512, 512)).save(work / "preview.png")
                return dict(room_id="0x0C", abyss_gbc=report)

            def render():
                return ws.library_preview(inspect, work, "room", 12, -2)

            with self.assertRaises(ws.Conflict):
                render()
            (root / "styles.json").write_text("{}")
            (root / "coverage.json").write_text(json.dumps(dict(styles_sha256=ws.digest(b"{}"))))
            self.assertEqual(render()["abyssStyle"], "onox")
            self.assertNotIn("art", render())
            report["generated"] = False
            with self.assertRaises(ws.Conflict):
                render()
            report["generated"] = True
            (root / "styles.json").write_text('{"changed":true}')
            with self.assertRaises(ws.Conflict):
                render()

    def test_inherited_graphics_candidate(self):
        with tempfile.TemporaryDirectory() as path:
            work = Path(path)

            def inspect(cmd, *args):
                if cmd == "dungeon-render":
                    self.assertIn("--graphics-entrance=0x25", args)
                    self.assertIn("--object-art", args)
                    return dict(room_id="0x36", graphics_entrance_id="0x25",
                                entrance_candidates=[dict(entrance_id="0x28")])
                return dict(room_id=54, properties={}, objects=[])

            with self.assertRaises(ws.Conflict):
                ws.library_preview(inspect, work, "room", 54, 37)

    def test_library_bindings(self):
        with tempfile.TemporaryDirectory() as tmp:
            work = Path(tmp)

            def request(kind, ident, variant, version="v"):
                return ws.library_reply(work, work, b"project", b"rom", {}, "v", 0,
                                        dict(kind=kind, id=ident, variant=variant, version=version))

            for bad in [("unknown", 0, 0), ("room", 336, 0), ("sheet", -1, 0),
                        ("room", True, -1), ("sheet", 223, 5), ("catalog", 0, 1)]:
                with self.assertRaises(ValueError):
                    request(*bad)
            with self.assertRaises(ws.Conflict):
                request("sheet", 223, 2, "stale")
            (work / "rom").write_bytes(b"rom")
            (work / "project.yaze").write_bytes(b"project")

            def prepare(path, *args):
                source = Path(path) / "base.sfc"
                source.write_bytes(b"rom")
                return source

            def inspect(path, source, cmd, *args):
                if cmd == "gfx-export":
                    Image.new("RGB", (128, 32)).save(Path(path) / "preview.png")
                    return dict(sheet="0xDF", world="special", project_source="/private/path")
                if cmd == "dungeon-render":
                    Image.new("RGB", (512, 512)).save(Path(path) / "preview.png")
                    return dict(room_id="0x56", main_blockset="0x02", graphics_entrance_id="0x79",
                                entrance_candidates=[dict(entrance_id="0x79")], slots=[dict(sheet="0x05", slot=0)])
                return dict(room_id=86, properties=dict(palette=1), objects=[], sprites=[], doors=[])

            with patch.object(ws, "prepare_native", side_effect=prepare), patch.object(
                    ws, "run_native", side_effect=inspect) as native:
                first = request("sheet", 223, 2)
                self.assertNotIn("private", json.dumps(first))
                self.assertEqual(request("sheet", 223, 2), first)
                self.assertEqual(native.call_count, 1)
                with self.assertRaises(ws.Conflict):
                    request("sheet", 223, 3)
                self.assertEqual(request("room", 86, 121)["slots"], [5])
                with self.assertRaises(ws.Conflict):
                    request("room", 86, 120)
                with self.assertRaises(ws.Conflict):
                    request("room", 86, -1)
                self.assertEqual((work / "rom").read_bytes(), b"rom")
                self.assertEqual((work / "project.yaze").read_bytes(), b"project")

    def test_sprite_review(self):
        old = {"code": 82, "x": 3, "y": 4}
        new = dict(old, x=33, y=55)
        draft = dict(page=0, version="v", phase=2, index=1, expected=old, proposed=new)
        row = dict(index=0, tile="(3,4)", sprite_id="0x52")
        result = dict(mode="dry-run", strategy="native-save", action="overworld-move-sprite",
                      write_status="dry-run", phase=2, parent_area="0x00", requested_screen="0x00",
                      list_before=[row, dict(row, index=1)],
                      list_after=[row, dict(row, index=1, tile="(33,55)")])
        with tempfile.TemporaryDirectory() as tmp, patch.object(ws, "run_native", return_value=result) as run:
            home = Path(tmp)
            root = home / "fixture"
            root.mkdir()
            (root / "rom").write_bytes(b"rom")
            (root / "project.yaze").write_bytes(b"project")
            (home / "art").mkdir()
            (home / "art/world.yaze").write_text("rom_filename=fixture")

            def stage(**overrides):
                return ws.stage_sprite(home, root, b"project", b"rom", 0, "v",
                                       {**draft, **overrides}, {"source_spec_sha1": "test"})

            with self.assertRaises(ws.Conflict):
                stage(version="other")
            for bad in [dict(index=-1), dict(phase=True), dict(phase=3), dict(proposed=old),
                        dict(proposed=dict(new, x=64)), dict(proposed=dict(new, code=256)),
                        dict(proposed=dict(new, write=True))]:
                with self.assertRaises(ValueError):
                    stage(**bad)
            run.assert_not_called()
            for wrong in [dict(index=0), dict(expected=dict(old, x=2)), dict(phase=0)]:
                with self.assertRaises(ws.Conflict):
                    stage(**wrong)
            self.assertFalse((home / "sync").exists())
            self.assertEqual(stage()["outcome"], "review")
            self.assertEqual(stage()["staged"], 1)
            args = run.call_args.args[2:]
            self.assertIn("--index=1", args)
            self.assertIn("--expect-id=0x52", args)
            self.assertNotIn("--write", args)
            self.assertEqual(len(list((home / "sync/0/sprites").glob("*.json"))), 1)
            result["list_after"][0] = dict(row, tile="(5,6)")
            with self.assertRaises(ws.Conflict):
                stage()
            run.side_effect = ws.subprocess.CalledProcessError(1, [], stderr=b"private Placement at test")
            response = stage()
            self.assertEqual(response["outcome"], "rejected")
            self.assertNotIn("private", response["reason"])
            self.assertEqual((root / "rom").read_bytes(), b"rom")

    def test_property_review(self):
        with tempfile.TemporaryDirectory() as tmp:
            home = Path(tmp)
            root = home / "project"
            root.mkdir()
            rom = b"fixture"
            project = b"fixture project"
            (root / "rom").write_bytes(rom)
            (root / "project.yaze").write_bytes(project)
            (home / "art").mkdir()
            (home / "art/world.yaze").write_text("rom_filename=fixture")
            draft = dict(page=9, version="v", expected={"main_palette": 1},
                         proposed={"main_palette": 2})
            result = {"Overworld Area Properties": dict(
                write=False, write_status="dry-run", verified_reload=True, sync_children=False,
                parent_map="0x00", screen_id="0x09",
                changes=dict(main_palette=dict(before="0x01", after="0x02")))}

            def stage(d):
                return ws.stage_properties(home, root, project, rom, 9, "v", d,
                                           {"source_spec_sha1": "test"})

            with patch.object(ws, "run_native", return_value=result) as native:
                with self.assertRaises(ws.Conflict):
                    stage(dict(draft, version="stale"))
                for key in ["write", "sync_children", "unknown"]:
                    with self.assertRaises(ValueError):
                        stage(dict(draft, expected={key: 0}, proposed={key: 1}))
                native.assert_not_called()
                native.side_effect = ws.subprocess.CalledProcessError(
                    1, ["z3ed"], stderr=b"private path exceeds max palette set")
                rejection = stage(draft)
                self.assertEqual(rejection["outcome"], "rejected")
                self.assertEqual(rejection["reason"], "Area palette is outside the project palette sets.")
                native.side_effect = None
                with self.assertRaises(ws.Conflict):
                    stage(dict(draft, expected={"main_palette": 0}))
                self.assertFalse((home / "sync").exists())
                self.assertEqual(stage(draft)["owner"], 0)
                self.assertEqual(stage(draft)["outcome"], "review")
                self.assertEqual(native.call_args.args[2:], (
                    "overworld-set-area-properties", "--map=0x09", "--main-palette=0x2"))
                self.assertEqual(len(list((home / "sync/9/properties").glob("*.json"))), 1)
                result["Overworld Area Properties"]["verified_reload"] = False
                with self.assertRaises(ws.Conflict):
                    stage(draft)
                self.assertEqual((root / "rom").read_bytes(), rom)
                self.assertEqual((root / "project.yaze").read_bytes(), project)

    def test_overlap(self):
        base = [0]*1024
        local = [1]+base[1:]
        remote = [2]+base[1:]
        with self.assertRaises(ws.Conflict):
            ws.merge(base, local, remote)
        self.assertEqual(ws.merge(base, local, local), local)
        self.assertEqual(ws.merge(base, local, [0,2]+base[2:]), [1,2]+base[2:])

    def test_reconnect(self):
        with tempfile.TemporaryDirectory() as tmp:
            home = Path(tmp)
            root = home / "fixture"
            root.mkdir()
            (home / "Oracle").mkdir()
            (home / "world-link.json").write_text(json.dumps(dict(project="fixture",path=str(root))))
            (home / "Oracle/1.json").write_text(json.dumps(dict(base="anchor")))
            rom = b"fixture"
            (root / "rom").write_bytes(rom)
            (root / "project.yaze").write_text("role=dev\nproject_id=fixture\nrom_filename=rom\nexpected_hash="+ws.hashlib.sha1(rom).hexdigest())
            snapshot = {f:f.read_bytes() for f in root.iterdir()}
            base = [0]*1024
            atlas = ws.image_data(Image.new("RGBA",(128,8192)))
            msg = dict(art=ws.digest(atlas), anchor="anchor", tiles=[1]+base[1:], baseTiles=base)
            with patch.dict("sys.modules", {"check_tile16_pins":object()}), patch.object(ws, "saved_page",return_value=([0,2]+base[2:],atlas)):
                a = ws.sync(home,1,msg)
                self.assertEqual(a["merged"][:2], [1,2])
                self.assertEqual(a["staged"],1)
                with patch.object(ws, "check_properties", side_effect=ws.subprocess.CalledProcessError(1, [])):
                    proposal = dict(page=1, version=a["version"], expected={"area_palette":1},
                                    proposed={"area_palette":2})
                    rejection = ws.sync(home, 1, dict(anchor="anchor", propertyDraft=proposal))
                    self.assertEqual(rejection["outcome"], "rejected")
                self.assertEqual(ws.sync(home,1,msg),a)
                self.assertEqual(ws.sync(home,1,msg),a)
                with patch.object(ws, "area_context", side_effect=ws.Conflict):
                    self.assertEqual(ws.sync(home, 1, dict(msg, areaContext=True)), a)
                with patch.object(ws, "area_context", return_value={"version": a["version"]}):
                    reply = ws.sync(home, 1, dict(msg, areaContext=True))
                    self.assertEqual(reply["context"]["version"], a["version"])
                    self.assertEqual(reply["context"]["savedAt"], int((root / "rom").stat().st_mtime))
                packets = list((home/"sync/1/review").glob("*.json"))
                self.assertEqual(len(packets),1)
                self.assertEqual(json.loads(packets[0].read_text())["cells"],[dict(x=0,y=0,expected=0,proposed=1)])
                (home / "Oracle/2.json").write_text(json.dumps(dict(base="anchor")))
                second = ws.sync(home,2,{**msg, "tiles":[3]+base[1:]})
                self.assertEqual(second["merged"][:2],[3,2])
                self.assertEqual(len(list((home / "sync").glob("*/review/*.json"))),2)
                # Revisions replace only this page. Undo withdraws its active review.
                ws.sync(home, 1, dict(msg, tiles=[4]+base[1:]))
                self.assertEqual(len(list((home/"sync/1/review").glob("*.json"))), 1)
                self.assertEqual(ws.sync(home, 1, dict(msg, tiles=base))["staged"], 0)
                self.assertEqual(len(list((home/"sync/1/review").glob("*.json"))), 0)
                self.assertEqual(len(list((home/"sync/1/history").glob("*.json"))), 2)
                self.assertEqual(len(list((home/"sync/2/review").glob("*.json"))), 1)
                for bad in [dict(anchor="other"),dict(art="old"),dict(tiles=[1,3]+base[2:])]:
                    with self.assertRaises(ws.Conflict):
                        ws.sync(home,1,{**msg,**bad})
                self.assertEqual(snapshot,{f:f.read_bytes() for f in root.iterdir()})


if __name__ == "__main__":
    unittest.main()
