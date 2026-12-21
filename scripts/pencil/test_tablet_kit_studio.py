"""Synthetic packets exercise the real adapter without running native commands."""
import json
from pathlib import Path
import sys
import tempfile
import unittest

from PIL import Image

import tablet_kit_studio as studio


class Conflict(Exception):
    pass


def write(path, value):
    path.parent.mkdir(parents=True,exist_ok=True)
    path.write_text(json.dumps(value))


class Fixture:
    def __init__(self, base):
        self.base = base
        self.root = base/"fixture"
        self.code = self.root/"compiler-source"
        self.kits = self.code/"Dungeons/Data/kits"
        self.profiles = self.code/"Dungeons/Data/wall_profiles"
        self.config = {"code_folder":"compiler-source"}
        self.key = dict(kind="room",id=333,variant=121,version="a"*64)
        self.compiled = False
        self.wrong = False
        self.info = dict(room_id=333,doors=[dict(index=0,position=2,type_id="0x00",
                                                   direction="South",tile_x=20,tile_y=24)])
        write(self.profiles/"wall_profiles.json",dict(profiles=[
            dict(name="ice",kit="frost",words="ice.words.json"),
            dict(name="dark",words="dark.words.json")]))
        for name in ("ice","dark"):
            write(self.profiles/(name+".words.json"),{})
        write(self.kits/"door.json",dict(native_patterns={"2716":"Frame_S"},stamps={"Frame_S":{}}))
        for name in ("frost","orphan"):
            write(self.kits/(name+".kit.json"),dict(kit=name,door_frames=dict(json="door.json",
                  native_grand_exit_rooms=["14D"]),sheets=[dict(slot=3,source="slot.txt")]))
        (self.kits/"slot.txt").write_text((".1234567"*16+"\n")*32)
        write(self.code/"Data/dungeons/expanded_doors.json",dict(doors=[dict(door_type="0x83",slug="unbuilt")]))
        write(self.code/"Data/graphics/yaze_editable_manifest.json",dict(assets=[
            dict(category="dungeon_kits",id="missing",editable_png="absent.png")]))
        (self.root/"rom").write_bytes(b"fixture")
        (self.root/"project.yaze").write_bytes(b"private")

    def prepare(self,tmp,*args):
        root=Path(tmp)
        (root/"compiler-source").mkdir()
        (root/"page.yaze").write_text("code_folder=compiler-source\n")
        (root/"base.sfc").write_bytes(b"fixture")
        return root/"base.sfc"

    def native(self,tmp,src,cmd,*flags):
        if cmd=="dungeon-describe-room":
            return self.info
        assert cmd=="dungeon-render" and "--kit-inspect" in flags and "--graphics-entrance=0x79" in flags
        options = dict(f[2:].split("=",1) for f in flags if "=" in f)
        row = dict(compiled=self.compiled,kits=[dict(name=n,owner=n) for n in ("orphan","frost")],
                   profiles=[dict(name="ice",kit="frost",rooms=[333],abyss=[]),
                             dict(name="dark",kit="",rooms=[],abyss=[333])],
                   offsets=[0x2716],grand=False,doors=[
                     dict(type=0,name="Open",faces={"South":0x2716},compiled=True,custom=False,portal=False),
                     dict(type=10,name="Grand",faces={"South":-1},compiled=True,custom=False,portal=False),
                     dict(type=129,name="Carved",slug="carved",base=0,faces={"South":-1},compiled=True,custom=True,portal=False),
                     dict(type=130,name="North only",faces={"North":-1},compiled=True,custom=True,portal=False)])
        if "kit-candidate" in options:
            row.update(candidate=options["kit-candidate"])
        if "kit-door" in options:
            row.update(door=json.loads(options["kit-door"]))
        Image.new("RGB",(512,512),"red" if "door" in row else "gray").save(options["output"])
        return dict(room_id="0x14D",graphics_entrance_id="0x78" if self.wrong else "0x79",
                    entrance_candidates=[dict(entrance_id="0x79")],tablet_kit=row,
                    wall_profile_source="compiled_wall_kit" if self.compiled else "project_wall_kit",
                    wall_kit_profile=dict(profile_name="ice",kit_name="frost"))

    def request(self,**kw):
        return studio.reply(self.base,self.root,b"private",b"fixture",self.config,"a"*64,4,
                            dict(room=self.key,**kw),self.prepare,self.native,Conflict)

    def packets(self):
        data=self.request()
        proposal=self.request(revision=data["revision"],choice="profile:ice",index=0,type=129)
        return data,proposal


class Tests(unittest.TestCase):
    def setUp(self):
        scratch=tempfile.TemporaryDirectory()
        self.addCleanup(scratch.cleanup)
        self.f=Fixture(Path(scratch.name))

    def test_union(self):
        data,proposal=self.f.packets()
        self.assertEqual(data["counts"],dict(kits=2,profiles=2,assets=1,documents=1,bindings=2))
        rows={r["id"]:r for r in data["rows"]}
        self.assertEqual(rows["profile:ice"]["frameUsers"],["frost","orphan"])
        self.assertEqual(rows["profile:dark"]["abyss"],[333])
        self.assertFalse(rows["asset:missing"]["available"])
        self.assertEqual(rows["profile:ice"]["nativeGrand"],[333])
        self.assertFalse(proposal["grand"])
        self.assertEqual(proposal["door"],[0,2,1,0,129])
        self.assertNotIn(str(self.f.root),json.dumps(data))

    def test_protection(self):
        revision=self.f.request()["revision"]
        for kind in (130,131):
            with self.assertRaises(ValueError):
                self.f.request(choice="current",revision=revision,index=0,type=kind)
        self.f.info["doors"].append(dict(self.f.info["doors"][0],index=1,type_id="0x12"))
        with self.assertRaises(ValueError):
            self.f.request(choice="current",revision=self.f.request()["revision"],index=0,type=129)
        self.f.wrong=True
        with self.assertRaises(Conflict):
            self.f.request()

    def test_stale_and_compiled(self):
        first=self.f.request()
        (self.f.kits/"slot.txt").write_text("missing")
        with self.assertRaises(Conflict):
            self.f.request(revision=first["revision"],choice="profile:ice")
        self.f.compiled=True
        data=self.f.request()
        self.assertTrue(all(not x["available"] for x in data["rows"]))
        with self.assertRaises(Conflict):
            self.f.request(revision=data["revision"],choice="profile:ice")
        self.assertEqual(self.f.request(revision=data["revision"],choice="current",index=0,type=129)["choice"],"current")

    def test_missing_and_alias(self):
        write(self.f.kits/"alias.kit.json",dict(kit="alias",graphics_source_kit="absent"))
        rows,_=studio.discover(self.f.code)
        self.assertFalse(next(x for x in rows if x["id"]=="kit:alias")["available"])
        with self.assertRaises(ValueError):
            studio.inside(self.f.code,"../external")


if __name__=="__main__":
    if len(sys.argv)==3 and sys.argv[1]=="--audit":
        # Static source census only. Native WKPM and selector resolution stay
        # authoritative for actual room renders.
        code = Path(sys.argv[2]).resolve()
        rows, counts = studio.discover(code)
        profiles = studio.read(code/"Dungeons/Data/wall_profiles/wall_profiles.json")
        normal, abyss = {}, {}
        for group in profiles["groups"]:
            for text in group["rooms"]:
                room = int(text,16)
                if group.get("world") == "abyss":
                    abyss.setdefault(room, group["profile"])
                else:
                    normal[room] = group["profile"]
        assert len(rows) == len({row["id"] for row in rows})
        assert counts["profiles"] == len(profiles["profiles"])
        assert counts["kits"] == len(list((code/"Dungeons/Data/kits").glob("*.kit.json")))
        assert all("profile:"+p["name"] in {row["id"] for row in rows} for p in profiles["profiles"])
        doors = studio.merged_doors(code,{"doors":[]})
        print(dict(counts, choices=len(rows), thumbnails=sum(bool(x["image"]) for x in rows),
                   groups=len(profiles["groups"]), primary=len(normal), abyss_declarations=len(abyss),
                   changed_in_abyss=sum(normal.get(k)!=v for k,v in abyss.items()),
                   sheet_overrides=sum(len(x["overrides"]) for x in rows),
                   shared_document_bindings=sum(len(x["frameUsers"])>1 for x in rows),
                   missing_or_partial=[x["id"] for x in rows if not x["available"]],
                   catalog_doors=len(doors)))
    elif len(sys.argv)==3 and sys.argv[1]=="--fixture":
        path=Path(sys.argv[2])
        f=Fixture(path)
        data,proposal=f.packets()
        write(path/"catalog.json",data)
        write(path/"proposal.json",proposal)
        write(path/"room.json",dict(**f.key,entrances=[121],image=data["image"],slots=[],blockset=3,objects=[],
              doorRows=[dict(index=0,x=20,y=24,name="Open",type=0,position=2,direction="South")]))
    else:
        unittest.main()
