"""Isolated pairing, guarded navigation, and indexed artwork delivery controls."""
import base64
import hashlib
import http.client
from http.server import HTTPServer
import json
from pathlib import Path
import tempfile
import threading
import unittest
from unittest.mock import patch

from PIL import Image

import studio_link as link
import tablet_sprite_studio as sprites
import world_host
import world_sync as ws


class StudioTests(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        root = self.home = Path(folder.name).resolve()
        (root / "world-link.json").write_text(json.dumps(dict(path=str(root), project="test")))
        (root / "Oracle").mkdir()
        self.source = dict(base="a"*64, count=4096, tiles=[0]*1024, art="b"*64, pngHash="c"*64)
        (root / "Oracle/97.json").write_text(json.dumps(dict(self.source, private="omit")))
        self.pair = dict(host="example.local", token="T"*43, cert="public certificate")
        rom = b"studio fixture"
        self.project = ("project_id=test\nrom_filename=rom\nrole=dev\ncode_folder=compiler-source\nexpected_hash="
                        + hashlib.sha1(rom).hexdigest()).encode()
        (root / "project.yaze").write_bytes(self.project)
        (root / "rom").write_bytes(rom)
        self.version = ws.digest(self.project + rom)
        self.state = dict(pid=30, session_id=7, unsaved=True, rom_path=str(root/"rom"),
                          project_path=str(root/"project.yaze"), rom_sha256=ws.digest(rom))
        self.control_calls = []

    def send(self, **message):
        return ws.sync(self.home, 97, dict(anchor=self.source["base"], **message))

    def test_pose_colors_use_authored_rows_and_world(self):
        calls = []

        def inspect(command, group, index):
            self.assertEqual(command, "palette-get-colors")
            name = group.split("=")[1]
            n = int(index.split("=")[1])
            calls.append((name, n))
            size = {"global_sprites": 60, "sprites_aux3": 7, "armors": 15,
                    "swords": 3, "shields": 4}[name]
            colors = [f"{i}: #{n * 256 + i + 1:06X} (RGB)" for i in range(size)]
            return {"Palette Colors": dict(group=name, palette_index=n,
                                           color_count=size, colors=colors)}

        source = sprites.PreviewPalettes(inspect)
        cell = dict(sheet=0x8a, row=1)
        pose = dict(frames=[[cell, cell], [cell, dict(sheet=None, row=2)]])
        source.attach(pose, [dict(world_scope="DW"), dict(world_scope="LW", active=False)])
        self.assertEqual(len(pose["palettes"]), 1)
        dark = pose["palettes"][0]
        self.assertEqual(dark["colors"], [0] + list(range(257, 264)))
        self.assertEqual(dark["source"], "Dark World · OBJ 1 · low")
        self.assertEqual(source.row(0xc5, 4, True)["colors"], [0] + list(range(310, 317)))
        self.assertEqual(calls, [("global_sprites", 1)])
        self.assertEqual(source.row(0xc5, 7, False)["colors"][1:], list(range(9,16)))
        self.assertEqual(source.row(0xc5, 5, False)["colors"], [0,1,2,3,1,2,3,4])
        self.assertNotEqual(source.row(0x82, 5, False), source.row(0x82, 6, False))
        invalid = sprites.PreviewPalettes(lambda *a: {"Palette Colors": {}})
        self.assertIsNone(invalid.row(0x8a, 1, True))
        cache = self.home / "sprites-0-0.json"
        directory = [dict(pose=pose), dict(pose=None)]
        packet = dict(kind="sprites", id=0, variant=0, version=self.version, directory=directory)

        def from_cache(version=self.version):
            cache.write_text(json.dumps(packet))
            return sprites.preview_for_sheet(self.home, version, 0x8a)

        self.assertEqual(from_cache(), dark)
        self.assertIsNone(from_cache("old"))
        shared = dict(frames=[[cell]])
        directory.append(dict(pose=shared))
        self.assertIsNone(from_cache())
        source.attach(shared, [])
        self.assertIsNone(from_cache())  # Same sheet and row in two worlds
        shared["frames"][0].append(dict(sheet=0x8a, row=6))
        source.attach(shared, [dict(world_scope="DW")])
        self.assertIsNone(from_cache())  # Different OBJ rows in one pose
        self.assertEqual(len(shared["palettes"]), 2)
        cache.write_text("{")
        self.assertIsNone(sprites.preview_for_sheet(self.home, self.version, 0x8a))

    def test_invitation_lifetime_and_custody(self):
        code = link.invitation(self.home,self.pair)
        auth = "Bearer " + code["token"]
        self.assertNotEqual(code["token"], self.pair["token"])
        self.assertEqual((self.home/link.OFFER).stat().st_mode & 0o077, 0)
        self.assertIsNone(link.redeem(self.home,"Bearer wrong",self.pair))
        with self.assertRaises(FileExistsError):
            link.invitation(self.home,self.pair)
        with patch("studio_link.time.time", return_value=10**12):
            self.assertIsNone(link.redeem(self.home,auth,self.pair))
        replacement = link.invitation(self.home,self.pair)
        link.cancel(self.home,code["token"])
        self.assertIsNone(link.redeem(self.home,auth,self.pair))
        result = link.redeem(self.home,"Bearer "+replacement["token"],self.pair)
        self.assertEqual(result,dict(page=97,source=self.source,token=self.pair["token"]))
        self.assertIsNone(link.redeem(self.home,"Bearer "+replacement["token"],self.pair))

    def test_invitation_endpoint(self):
        # Bind only to an ephemeral loopback port. No running helper is contacted.
        with patch.object(world_host,"private",self.home), patch.object(world_host,"pair",self.pair,create=True), \
             HTTPServer(("127.0.0.1",0),world_host.Handler) as server:
            def request(token, page=97, headers=None, body=b""):
                worker = threading.Thread(target=server.handle_request)
                worker.start()
                connection = http.client.HTTPConnection(*server.server_address, timeout=4)
                connection.request("POST",f"/v1/{page}/studio-pair",body,
                                   dict(headers or {}, Authorization="Bearer "+token))
                response = connection.getresponse()
                result = response.status,response.read()
                connection.close()
                worker.join(timeout=4)
                return result

            code = link.invitation(self.home,self.pair)["token"]
            for status, _ in (request("bad"),request(code,96),request(code,headers=dict(Origin="test")),
                              request(code,body=b"extra")):
                self.assertEqual(status,403)
            status, body = request(code)
            self.assertEqual(status,200)
            self.assertEqual(json.loads(body),dict(page=97,source=self.source,token=self.pair["token"]))
            self.assertEqual(request(code)[0],403)

    def control(self, body):
        self.control_calls.append(body)
        if body["command"] == "status":
            return dict(status="ok",state=self.state,capabilities=dict(commands=["workspace.view.open"]))
        self.assertEqual(body["command"],"workspace.view.open")
        self.assertEqual(body["mode"],"workbench")
        self.assertEqual(body["placement"],"docked")
        self.assertTrue(body["focus"])
        self.assertEqual(body["expected"],{k:v for k,v in self.state.items() if k != "unsaved"})
        view = {key: body[key] for key in ("kind", "id", "mode", "placement")}
        return dict(status="ok", requested_view=view, current_id=body["id"],
                    state=dict(self.state, workspace_views=[view]))

    def test_return_to_open_desktop_documents(self):
        room = dict(kind="room",id=75,mode="workbench",placement="pending",title="secret")
        sheet = dict(kind="sheet",id=142,mode="focused",panel="local-only")
        self.state["workspace_views"] = [room, room, sheet, dict(room,id=True), dict(room,id=336),
            dict(sheet,id=223), dict(room,kind="project"), dict(sheet,mode="unknown"), None]
        with patch.object(link,"control",self.control):
            reply = self.send(desktop=dict(check=True))
        self.assertEqual(reply["workspaces"],[
            dict(kind="room",id=75,variant=-1,version=self.version),
            dict(kind="sheet",id=142,variant=0,version=self.version)])
        self.assertEqual(self.control_calls,[dict(command="status")])

    def test_navigation_and_session_drift(self):
        with patch.object(link,"control",self.control):
            reply = self.send(desktop=dict(check=True))
            self.assertEqual(set(reply), {"area","version","session","staged","unsaved","navigation"})
            self.assertTrue(reply["unsaved"])
            self.assertTrue(reply["navigation"])
            def show(kind="room", ident=75, variant=-1, **extra):
                key = dict(kind=kind,id=ident,variant=variant,version=self.version)
                key.update(extra)
                return self.send(desktop=dict(session=reply["session"],key=key))

            self.assertEqual(show()["opened"]["id"],75)
            self.assertEqual(show("sheet",142,0)["opened"]["kind"],"sheet")
            self.assertEqual(len([c for c in self.control_calls if c["command"] != "status"]),2)
            self.control_calls.clear()
            for args in [("room",75,12),("room",336,-1),("room",True,-1),("room",1,-2),
                         ("sheet",223,0),("sheet",1,1),("rom",0,-1)]:
                with self.assertRaises(ws.Conflict):
                    show(*args)
            for extra in [dict(version="other"),dict(path="any")]:
                with self.assertRaises(ws.Conflict):
                    show(**extra)
            for key, value in [("rom_sha256","old"),("pid",31),("session_id",1),
                               ("project_path",str(self.home/"other")),("rom_path",None)]:
                with patch.dict(self.state,{key:value}),self.assertRaises(ws.Conflict):
                    show()
            with self.assertRaises(ws.Conflict):
                self.send(desktop=dict(check=True),tiles=[])
            self.assertTrue(all(c == dict(command="status") for c in self.control_calls))
            with patch.object(link, "control", return_value=dict(status="ok",state=self.state)) as old:
                self.assertFalse(self.send(desktop=dict(check=True))["navigation"])
                with self.assertRaises(ws.Conflict):
                    show()
                self.assertEqual(old.call_count, 2)
            with patch.dict(self.state, {"pending_action": True}), self.assertRaises(ws.Conflict):
                show()
            for field in ("pid", "rom_sha256", "workspace_views"):
                original = self.control(dict(command="status"))
                view = dict(kind="room", id=75, mode="workbench", placement="docked")
                after = dict(self.state, workspace_views=[view])
                after[field] = [] if field == "workspace_views" else "changed"
                bad = dict(status="ok", requested_view=view, current_id=75, state=after)
                with patch.object(link, "control", side_effect=[original, bad]), self.assertRaises(ws.Conflict):
                    show()
            with patch.object(link,"control",side_effect=[self.control(dict(command="status")),
                    dict(status="ok",requested_view=dict(kind="room",id=75),current_id=2)]), \
                    self.assertRaises(ws.Conflict):
                show()

    def test_object_art_receipt_stays_with_its_entrance(self):
        key = dict(kind="room",id=101,variant=50,version=self.version)
        before = bytes(4096)
        sheet = dict(sheet=8,window="Room override",backing=0,colors=list(range(16)),row=0,upper=[])
        room = dict(incomplete=False,objects=[dict(index=0,id=256,x=0,y=0)],art=dict(
            pages=[sheet],sheets=[dict(limit=7,fingerprint=ws.digest(before),
                                       indices=base64.b64encode(before).decode())],
            assembly=[[dict(page=0,tile=33)]]))
        tile = dict(page=0,tile=33,sheet=8,window="Room override",fingerprint=ws.digest(before),
                    after=base64.b64encode(bytes([3])*64).decode())
        draft = dict(room=key,occurrence=0,changes=[tile])
        with patch.object(ws,"prepare_native",return_value=self.home/"rom"), \
                patch.object(ws,"library_preview",return_value=room):
            # Start without a Mac cache. A room preloaded on the iPad must
            # still open for desktop review with its exact entrance binding.
            binding = self.home / "sync/library/room-101-50.json"
            self.assertFalse(binding.exists())
            reply = self.send(objectArtV2=draft)
            saved = json.loads(binding.read_bytes())
            self.assertEqual({k:saved[k] for k in key},key)
            self.assertEqual(saved["roomBinding"],2)
            self.assertEqual(saved["objects"],room["objects"])
            self.assertEqual(saved["art"]["sheets"][0]["fingerprint"],ws.digest(before))
            self.assertTrue(saved["art"]["pages"][0]["reserved"])
            self.assertFalse(binding.with_name("room-101--1.json").exists())
            binding.unlink()
            self.assertEqual(reply,self.send(objectArtV2=draft))
            self.assertEqual(json.loads(binding.read_bytes()),saved)
            self.assertEqual((reply["area"],reply["room"],reply["occurrence"]),(97,key,0))
            path = self.home / "sync/object-art" / reply["receipt"]
            self.assertEqual(ws.digest((path/"review.json").read_bytes()),reply["receipt"])
            packet = json.loads((path/"review.json").read_bytes())
            self.assertEqual(packet["entrance"],50)
            self.assertEqual(ws.digest((path/"preview.png").read_bytes()),packet["previewDigest"])
            self.assertEqual(ws.digest((path/"0-sheet-08.png").read_bytes()),packet["sheets"][0]["pngDigest"])
            with Image.open(path/"preview.png") as preview:
                self.assertEqual(preview.size,(256,32))
                self.assertEqual(preview.getpixel((8,16)),(0,0,0))
                self.assertEqual(preview.getpixel((136,16)),(24,0,0))
            with Image.open(path/"0-sheet-08.png") as pack:
                self.assertEqual(pack.tobytes().count(3),64)
            with self.assertRaises(ws.Conflict):
                self.send(objectArtV2=dict(draft,changes=[dict(tile,window="Global")]))
        self.assertEqual((self.home/"rom").read_bytes(),b"studio fixture")

    def test_catalog_entries_and_aliased_characters(self):
        root = self.home/"compiler-source"
        first, second = ("Data/graphics/npcs/" + s + ".png" for s in ("lamps", "bells"))
        (root/"Data/graphics/npcs").mkdir(parents=True)
        (root/"Data/npcs").mkdir()
        (root/"Data/npcs/npc_roster.json").write_text(json.dumps(
            dict(format="oracle_npc_roster_v1", npcs=[
                dict(sprite_id="$30",subtype=-1,editable_png=file,label=name)
                for file, name in [(first,"Lamp"), (second,"Bell"), (second,"Chime")]])))
        (root/"Data/sprite_catalog.json").write_text(json.dumps(
            dict(format="oracle_sprite_catalog_v1", sprites={
                "0x30":dict(primary_name="Vendor",variants=[dict(subtype=None,display_label="General")])})))
        png = Image.frombytes("P",(128,40),bytes(4096)+sprites.SWATCHES)
        png.putpalette(bytes(range(48)))
        for asset in first,second:
            png.save(root/asset, transparency=0)
        rows = sprites.directory(root)
        self.assertTrue(all(type(r["subtype"]) is int for r in rows))
        digest = next(r["drawing"]["digest"] for r in rows if r["name"] == "Chime")
        draft = dict(sprite=48,subtype=-1,version=self.version,digest=digest,
                     pixels=base64.b64encode(bytes([7])*4096).decode(),study="Variation B")
        result = self.send(spriteStudy=draft)
        manifest = json.loads((self.home/"sync/sprite-review"/result["receipt"]/"review.json").read_bytes())
        self.assertEqual(base64.b64decode(manifest["original"]), bytes(4096))
        self.assertEqual(manifest["asset"],second)
        self.assertEqual(manifest["name"],"Bell / Chime")
        with self.assertRaises(ws.Conflict):
            self.send(spriteStudy=dict(draft,digest="f"*64))

    def test_extended_packs_keep_all_pages(self):
        root = self.home / "compiler-source"
        roster = root / "Data/npcs/npc_roster.json"
        roster.parent.mkdir(parents=True)
        for pages, asset in [(1, "Data/graphics/sprites/example_editable.png"),
                             (2, "Data/graphics/npcs/pair.png"),
                             (3, "Data/graphics/editable/cast/cast_editable.png")]:
            with self.subTest(pages=pages):
                image = root / asset
                image.parent.mkdir(parents=True, exist_ok=True)
                roster.write_text(json.dumps(dict(format="oracle_npc_roster_v1",npcs=[
                    dict(sprite_id="$30",subtype=2,editable_png=asset,label="Test cast")])))
                raw = b"".join(bytes([i+1])*4096 for i in range(pages))
                png = Image.frombytes("P",(128,32*pages+8),raw+sprites.SWATCHES)
                png.putpalette(bytes(range(48)))
                png.save(image, transparency=0)
                source = image.read_bytes()
                art = sprites.directory(root)[-1]["drawing"]
                self.assertEqual(base64.b64decode(art["indices"]),raw)
                pixels = raw[:-1]+bytes([7])
                draft = dict(sprite=48,subtype=2,version=self.version,digest=art["digest"],
                             pixels=base64.b64encode(pixels).decode(),study="Variation A")
                result = self.send(spriteStudy=draft)
                with Image.open(self.home/"sync/sprite-review"/result["receipt"]/"editable.png") as review:
                    self.assertEqual(review.tobytes(),pixels+sprites.SWATCHES)
                    self.assertEqual(review.size,png.size)
                self.assertEqual(image.read_bytes(),source)
                other = bytes(4096 if pages > 1 else 8192)
                with self.assertRaises(ws.Conflict):
                    self.send(spriteStudy=dict(draft,pixels=base64.b64encode(other).decode()))
        for unbound in ("Data/graphics/sprites/raw.png", "Data/graphics/other/helper_editable.png"):
            path = root / unbound
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(source)
            self.assertEqual(sprites.read_portrait(root, unbound), (None, None))

    def test_indexed_pack_and_stale_review(self):
        root = self.home / "compiler-source"
        asset = "Data/graphics/npcs/small.png"
        image = root / asset
        image.parent.mkdir(parents=True)
        roster = root / "Data/npcs/npc_roster.json"
        roster.parent.mkdir(parents=True)
        roster.write_text(json.dumps(dict(format="oracle_npc_roster_v1",npcs=[
            dict(sprite_id="$30",subtype=2,editable_png=asset,label="Lamp keeper")])))
        png = Image.frombytes("P",(128,40),bytes(4096)+sprites.SWATCHES)
        png.putpalette(bytes(range(48)))
        png.save(image, transparency=0)
        source = image.read_bytes()
        row = sprites.directory(root)[-1]
        art = row["drawing"]
        self.assertEqual(base64.b64decode(art["indices"]),bytes(4096))
        self.assertEqual(art["colors"][15],0x2d2e2f)
        pixels = bytes(i%16 for i in range(4096))
        draft = dict(sprite=48,subtype=2,version=self.version,digest=art["digest"],
                     pixels=base64.b64encode(pixels).decode(),study="Variation A")
        result=self.send(spriteStudy=draft)
        self.assertEqual(result,self.send(spriteStudy=draft))
        folder = self.home/"sync/sprite-review"/result["receipt"]
        with Image.open(folder/"editable.png") as review:
            self.assertEqual(review.mode,"P")
            self.assertEqual(review.info["transparency"],0)
            self.assertEqual(bytes(review.getpalette()[:48]),bytes(range(48)))
            self.assertEqual(review.tobytes(),pixels+sprites.SWATCHES)
        self.assertEqual(image.read_bytes(),source)
        self.assertFalse((self.home/"sync/editor-review").exists())
        for extra in (dict(study="Source"),dict(subtype=True),dict(sprite=47),dict(version="old"),
                      dict(pixels=art["indices"]),dict(pixels=base64.b64encode(bytes([16])*4096).decode()),
                      dict(pixels=""),dict(path=asset),dict(digest="invalid")):
            with self.assertRaises(ws.Conflict):
                self.send(spriteStudy=dict(draft,**extra))
        png.putpalette(bytes(range(48,96)))
        png.save(image,transparency=0)
        with self.assertRaises(ws.Conflict):
            self.send(spriteStudy=draft)
        png.putpixel((8,32),0)
        png.save(image,transparency=0)
        self.assertIsNone(sprites.directory(root)[-1]["drawing"])
        (root/"outside.png").write_bytes(source)
        image.unlink()
        image.symlink_to(root/"outside.png")
        self.assertIsNone(sprites.directory(root)[-1]["drawing"])
        self.assertEqual([folder],list(folder.parent.iterdir()))

    def test_planning_library_and_symlink_guard(self):
        code = self.home / "compiler-source"
        data = code / "Data"
        (data / "planning").mkdir(parents=True)
        (data / "location_registry.json").write_text(json.dumps(dict(
            dungeons=dict(D1=dict(name="Mushroom Grotto", entrance_id="0x26",
                                  entrance_room="0x4A", ow_screen="0x10",
                                  blockset=7, palette=15, theme="forest",
                                  boss=dict(name="Manhandla"),
                                  dungeon_item="Slingshot", big_chest_room="0x2A",
                                  rooms={"0x4A": dict(name="Entry", floor="F1")})),
            shrines=dict(S1=dict(name="Shrine", entrance_room="0x86")),
        )))
        (data / "planning" / "Story_Event_Graph.md").write_text(
            "| Event ID | Event Name | Flags Set/Cleared | Locations/Rooms | Scripts/Routines | Text IDs | Evidence | Last Verified | Notes |\n"
            "| --- | --- | --- | --- | --- | --- | --- | --- | --- |\n"
            "| EV-001 | Intro | IntroState++ | OW 0x33 | intro.asm | 0x10 | code | 2026 | Start |\n"
            "| not-an-id | Skip | - | - | - | - | - | - | - |\n"
        )
        (data / "resource_claims.json").write_text(json.dumps(dict(claims=[
            dict(id="c1", surface="rom_bank", resource="rom:bank$2A", owner="owner",
                 label="Bank 2A", mode="exclusive", start="0x150000", end="0x158000"),
        ])))
        (data / "room_state.json").write_text(json.dumps(dict(rooms=[
            dict(room="04B", mode="shutters_stay_open", clear_tags=["AE"]),
        ])))
        (data / "dungeon_metadata.json").write_text(json.dumps(dict(
            D1=dict(name="Mushroom Grotto", entrance_room="0x4A",
                    expected_blockset=7, expected_palette=15, rooms={"0x4A": {}}),
        )))
        reply = self.send(library=dict(kind="planning", id=0, variant=0, version=self.version))
        self.assertEqual(reply["kind"], "planning")
        self.assertEqual(len(reply["locations"]), 2)
        self.assertEqual(reply["locations"][0]["boss"], "Manhandla")
        self.assertEqual([e["id"] for e in reply["events"]], ["EV-001"])
        self.assertEqual(len(reply["claims"]), 1)
        self.assertEqual(reply["roomStates"][0]["clearTags"], ["AE"])
        self.assertEqual(reply["dungeons"][0]["roomCount"], 1)
        self.assertEqual(len(reply["planningRevision"]), 64)
        outside = self.home / "outside.json"
        outside.write_text("{}")
        (data / "resource_claims.json").unlink()
        (data / "resource_claims.json").symlink_to(outside)
        with self.assertRaises(ws.Conflict):
            self.send(library=dict(kind="planning", id=0, variant=0, version=self.version))

    def test_dialogue_review_staging_and_conflicts(self):
        fake = dict(
            messages=[
                dict(id=0x12, bank="ROM", text="Old text[2]line two."),
                dict(id=0x18E, bank="Compiler source", text="Hello[V]world."),
            ],
            spriteLinks=[],
            chestLinks=[],
            actorScripts=[],
            dialogueRevision="d" * 64,
        )
        orig_rom = (self.home / "rom").read_bytes()
        orig_proj = (self.home / "project.yaze").read_bytes()
        with patch.object(ws, "prepare_native", return_value=self.home / "rom"), \
             patch.object(ws, "dialogue_library", return_value=fake):
            body = dict(
                version=self.version,
                dialogueRevision="d" * 64,
                drafts=[dict(id=0x12, bank="ROM",
                             before="Old text[2]line two.",
                             after="New text[2]line two.")],
            )
            first = self.send(dialogueReview=body)
            second = self.send(dialogueReview=body)
            self.assertEqual(first, second)
            self.assertEqual(first["staged"], 1)
            folder = self.home / "sync/dialogue-review" / first["receipt"]
            review = json.loads((folder / "review.json").read_bytes())
            self.assertEqual(review["schema"], "yaze.ipad.dialogue_review.v1")
            diff_text = (folder / "diff.txt").read_text()
            self.assertIn("-Old text[2]line two.", diff_text)
            self.assertIn("+New text[2]line two.", diff_text)
            for bad in (
                dict(dialogueRevision="e" * 64),
                dict(drafts=[dict(id=0x12, bank="ROM", before="Wrong", after="New")]),
                dict(drafts=[dict(id=0x12, bank="ROM", before="Old text[2]line two.", after="Old text[2]line two.")]),
                dict(drafts=[dict(id=0x999, bank="ROM", before="x", after="y")]),
                dict(drafts=[]),
            ):
                with self.assertRaises(ws.Conflict):
                    self.send(dialogueReview=dict(body, **bad))
        self.assertEqual((self.home / "rom").read_bytes(), orig_rom)
        self.assertEqual((self.home / "project.yaze").read_bytes(), orig_proj)


if __name__ == "__main__":
    unittest.main()
