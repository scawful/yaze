"""Isolated simulator projects. Synthetic by default, with optional private room renders."""
import base64
import hashlib
import io
import json
from pathlib import Path
import shutil
import sys

from PIL import Image, ImageDraw

from tablet_sprite_studio import SWATCHES, read_portrait

BASE, VERSION = "a" * 64, "b" * 64
COLORS = bytes.fromhex("000000 142034 32415e 577495 82adbd a0d7ca f7e6ad ef8455 "
                       "702745 aa4664 dc6890 54435e 71588e 967ccd b6acd5 e7e4fa")


def b64(data):
    return base64.b64encode(data).decode()


def png(img):
    out = io.BytesIO()
    img.save(out, "PNG")
    return b64(out.getvalue())


def write(path, **values):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(values))


def copy_project(source, copy):
    """Keep the original project and all of its external paths out of the test."""
    if (source.suffix != ".yazeproj" or source.is_symlink() or copy.exists()
            or any(item.is_symlink() for item in source.rglob("*"))):
        raise ValueError("Expected a portable project without symlinks and a new destination")
    lines = (source/"project.yaze").read_text().splitlines()
    fields = dict(row.split("=", 1) for row in lines if "=" in row)
    paths = [Path(v.strip()) for v in fields.values()]
    if (fields.get("rom_filename") != "rom" or any(p.is_absolute() or ".." in p.parts for p in paths)
            or fields.get("expected_hash") != hashlib.sha1((source/"rom").read_bytes()).hexdigest()):
        raise ValueError("Expected relative paths and a verified, self-contained ROM")
    shutil.copytree(source,copy)
    return fields


def make_project(home, version=VERSION, link=None):
    art = home / "YazePencil/Oracle"
    if (art / "ready").exists():
        raise ValueError("Use a new fixture container")
    source = dict(base=BASE, art="c"*64, pngHash="d"*64, count=4096, tiles=[0]*1024)
    if link:
        # The linked test starts with just the QR response. Every catalog,
        # room, sheet and character on the simulator must arrive over TLS.
        write(art.parent/"Studio.json", source=source, **link)
        return
    write(art / "97.json", **source)
    lib = home / "Yaze/Overworld" / BASE / "Library"
    folder = lib / version

    def save(kind, ident, variant=0, **extra):
        out = lib if kind == "catalog" else folder
        write(out / f"{kind}-{ident}-{variant}.json", version=version, id=ident,
              variant=variant, kind=kind, **extra)

    names = ["Cistern", "North gallery", "Archway", "Hall of lamps"]
    save("catalog", 0, rooms=[dict(id=75+i, name=s, detail="Test hall") for i, s in enumerate(names)],
         sheets=[dict(id=n, name=s, detail="Test patterns") for n, s in
                 [(142, "Glow moth"), (143, "Masonry"), (224, "Tiles")]])

    sheet = Image.new("P", (128, 32))
    sheet.putpalette(COLORS)
    d = ImageDraw.Draw(sheet)
    for i in range(16):
        x, y = i%8 * 16, i//8 * 16
        d.polygon([(x+7,y+8),(x+1,y+i%4),(x,y+7),(x+4,y+11),(x+2,y+14),(x+8,y+11),
                   (x+13,y+14),(x+11,y+11),(x+15,y+7),(x+14,y+i%4)],fill=4+i%3,outline=1)
        d.rectangle((x+7,y+5,x+8,y+12),fill=7)
        d.point((x+3,y+5),fill=1)
        d.point((x+12,y+5),fill=1)
    raw = sheet.tobytes()
    digest = hashlib.sha256(raw).hexdigest()
    indexed = dict(fingerprint=digest, indices=b64(raw), limit=7)
    words = [(r>>3) | (g>>3)<<5 | (b>>3)<<10 for r,g,b in zip(COLORS[0::3],COLORS[1::3],COLORS[2::3])]
    rgb = [int.from_bytes(COLORS[i:i+3], "big") for i in range(0, 48, 3)]
    page = dict(slot=0, sheet=142, row=0, window="Global", backing=0, upper=[], colors=words,
                image=png(sheet), owner="Shared sheet", reserved=False,
                clearance=f"{version}/Global/142/{digest}")
    save("sheet", 142, image=png(sheet), sheetDigest=digest, window="global", sheetChecked=True,
         art=dict(palette=0, pages=[page], sheets=[indexed], placements=[]))

    room = Image.new("RGB", (512,512), "#1a2335")
    d = ImageDraw.Draw(room)
    for y in range(48,464,16):
        for x in range(48,464,16):
            d.rectangle((x,y,x+14,y+14), fill="#334561" if (x+y)%32 else "#31425c")
    for block in range(32,480,32):
        for x,y in [(block,32),(block,448),(32,block),(448,block)]:
            d.rectangle((x,y,x+31,y+31), fill="#718c9e", outline="#29344a", width=2)
            d.rectangle((x+4,y+4,x+27,y+25), fill="#537086", outline="#aac3d7", width=2)
    objects, assembly, uses, recs = [], [], [], []
    for i,(x,y) in enumerate([(30,30),(14,14),(46,14),(14,46),(46,46)]):
        objects.append(dict(name="Moth crest",id=256,index=i,x=x,y=y))
        recs.append(dict(index=i,x=x,y=y,layer=0,size=0,kind=256,options=0,both=False,
                         valid=True,source="vanilla_object_catalog"))
        tiles = [v*16+u for v in range(4) for u in range(4)]
        uses.append([dict(page=0,tiles=tiles)])
        assembly.append([dict(x=x+n%4,y=y+n//4,tile=t,page=0,layer=0,flip=0) for n,t in enumerate(tiles)])
        room.paste(sheet.crop((0,0,32,32)).convert("RGB"),(x*8,y*8))
    save("room",75,-1,roomBinding=2, incomplete=False, image=png(room), entrances=[50], defaultEntrance=50,
         entranceSource="Test gate", slots=[142], blockset=3, objects=objects, doors=0, sprites=1,
         actors=[dict(sprite=7,name="Glow moth",x=10,y=12)],doorRows=[],
         construction=dict(rows=recs,catalog=[],profile="test_hall"),
         art=dict(palette=0,assembly=assembly,pages=[page],placements=uses,sheets=[indexed]))

    path = "Data/graphics/npcs/lantern.png"
    f = home / "tmp" / path
    f.parent.mkdir(parents=True,exist_ok=True)
    npc = Image.frombytes("P",(128,40),raw+SWATCHES)
    npc.putpalette(COLORS)
    npc.save(f,transparency=0)
    thumb, drawing = read_portrait((home/"tmp").resolve(),path)
    f.unlink()
    tall_path = "Data/graphics/editable/lanterns/cast_editable.png"
    tall_file = home / "tmp" / tall_path
    tall_file.parent.mkdir(parents=True, exist_ok=True)
    tall = Image.frombytes("P", (128,104), raw + bytes([1])*4096 + bytes([2])*4096 + SWATCHES)
    tall.putpalette(COLORS)
    tall.save(tall_file, transparency=0)
    tall_thumb, tall_drawing = read_portrait((home/"tmp").resolve(),tall_path)
    tall_file.unlink()
    frames = [[dict(x=u*8,y=v*8,piece=0,flip=0,obj=256+2*i+u+16*v,row=0,sheet=142)
               for v in range(2) for u in range(2)] for i in range(4)]
    pose = dict(label="Moth",frames=frames,clips=[dict(first=0,last=3,delay=6,state="Fly",facing="Up")])
    save("sprites",0,directory=[
        dict(sprite=7,subtype=-1,name="Glow moth",category="Enemies",group="Bugs",
             paths=[],asset="",messages=[],pose=pose,candidates=dict(slot=0,sheets=[142])),
        dict(sprite=48,subtype=2,name="Lamp keeper",category="NPCs",group="NPCs",
             paths=[],asset=path,thumbnail=thumb,drawing=drawing,messages=[]),
        dict(sprite=49,subtype=0,name="Lantern cast",category="NPCs",group="NPCs",
             paths=[],asset=tall_path,thumbnail=tall_thumb,drawing=tall_drawing,messages=[]),
        dict(sprite=50,subtype=0,name="Librarian",category="NPCs",group="NPCs",
             paths=[],asset=path,thumbnail=thumb,drawing=drawing,messages=[]),
        dict(sprite=50,subtype=0,name="Bookbinder",category="NPCs",group="NPCs",
             paths=[],asset=tall_path,thumbnail=tall_thumb,drawing=tall_drawing,messages=[]),
        dict(sprite=52,subtype=-1,name="Night moth",category="Enemies",group="Bugs",
             paths=[],asset="",messages=[],candidates=dict(slot=0,sheets=[142,143]))])
    save("spriteArt",142,-1,spriteArt=dict(indices=b64(raw),digest=digest,colors=rgb[:8],
                                            project=True,half="low"))
    d_messages = [
        dict(id=0x12, bank="ROM", text="Meet me at the cistern[2]before dusk.[K][V]Bring the lantern."),
        dict(id=0x18E, bank="Compiler source", text="T[D:2C]gle maps [D:50] sea[2]for a small fee.[V]OK!"),
    ]
    d_links = [dict(sprite=7, name="glow_moth", message=0x12)]
    d_chests = [dict(room=75, index=0, item=0x0E, name="Lantern", message=0x12)]
    d_rev = hashlib.sha256(json.dumps([d_messages, d_links, d_chests], sort_keys=True).encode()).hexdigest()
    write(lib / "dialogue-0-0.json", version=version, id=0, variant=0, kind="dialogue",
          messages=d_messages, spriteLinks=d_links, chestLinks=d_chests, dialogueRevision=d_rev)
    p_locations = [dict(
        id="D_cistern", kind="dungeon", name="Cistern Test Hall", entrance="0x26",
        entranceRoom="0x4B", owScreen="0x10", blockset=3, palette=0, theme="stone",
        boss="Moth Warden", dungeonItem="Lantern", bigChestRoom="0x4B",
        rooms=[dict(roomId="0x4B", name="Cistern", floor="F1")],
    )]
    p_events = [dict(
        id="EV-001", name="Cistern awakened", flags="Story_Cistern", locations="Room 0x4B",
        scripts="moth.asm", textIds="0x12", evidence="test", verified="code", notes="Synthetic fixture",
    )]
    p_claims = [dict(
        id="test-bank-claim", surface="rom_bank", resource="rom:bank$2A",
        owner="test-owner", label="Synthetic claim", mode="exclusive",
        start="0x150000", end="0x158000",
    )]
    p_states = [dict(room="04B", mode="shutters_stay_open", clearTags=["AE"])]
    p_dungeons = [dict(
        id="D_cistern", name="Cistern Test Hall", entranceRoom="0x4B",
        expectedBlockset=3, expectedPalette=0, roomCount=1,
    )]
    p_rev = hashlib.sha256(json.dumps(
        [p_locations, p_events, p_claims, p_states, p_dungeons], sort_keys=True
    ).encode()).hexdigest()
    write(lib / "planning-0-0.json", version=version, id=0, variant=0, kind="planning",
          locations=p_locations, events=p_events, claims=p_claims,
          roomStates=p_states, dungeons=p_dungeons, planningRevision=p_rev)
    (art/"ready").touch()


def make_poses(home, source):
    """Use only the checked single-row and mixed-row sprite files from the private cache."""
    art = home / "YazePencil/Oracle"
    lib = home / "Yaze/Overworld" / BASE / "Library"
    if lib.exists() or (art / "ready").exists() or source.is_symlink() or not source.is_dir():
        raise ValueError("Use a fresh simulator and a dedicated sprite cache")

    def read(kind, ident, variant=0):
        file = source / f"{kind}-{ident}-{variant}.json"
        if file.is_symlink() or not file.is_file():
            raise ValueError("Missing local data")
        data = json.loads(file.read_bytes())
        if (data["kind"], data["id"], data["variant"]) != (kind, ident, variant):
            raise ValueError("Mismatched cache entry")
        return data

    roster = read("sprites", 0)
    version = roster["version"]
    if len(version) != 64 or any(c not in "0123456789abcdef" for c in version):
        raise ValueError("Invalid version")
    sheets, entries = [], []
    for sprite, sheet, rows in [(14, 138, [1]), (239, 141, [6, 4])]:
        entry, = [v for v in roster["directory"] if v["sprite"] == sprite and v["subtype"] == -1]
        pose = entry["pose"]
        colors = {p["row"]: p["colors"] for p in pose["palettes"] if p["sheet"] == sheet}
        if any(pose["frames"][i*7][0]["row"] != r for i, r in enumerate(rows)) or set(colors) != set(rows):
            raise ValueError("Expected the known sprite frames and their authored OBJ rows")
        for kind, variant in [("sheet", 0), ("spriteArt", -1)]:
            value = read(kind, sheet, variant)
            if value["version"] != version:
                raise ValueError("Inconsistent cache")
            write(lib/version/f"{kind}-{sheet}-{variant}.json", **value)
        print("Sprite", sprite, "ink 2", [f"#{colors[r][2]:06X}" for r in rows], flush=True)
        entries.append(entry)
        sheets.append(dict(id=sheet, name=entry["name"], detail="Pose check"))
    roster["directory"] = entries
    write(lib/version/"sprites-0-0.json", **roster)
    write(lib/"catalog-0-0.json", version=version, id=0, variant=0, kind="catalog",
          rooms=[], sheets=sheets)
    write(art/"97.json", base=BASE, art="c"*64, pngHash="d"*64, count=4096, tiles=[0]*1024)
    (art/"ready").touch()


def make_rooms(home, source):
    """Copy just two checked room/entrance pairs into a disposable offline library."""
    art = home / "YazePencil/Oracle"
    lib = home / "Yaze/Overworld" / BASE / "Library"
    if (art / "ready").exists() or lib.exists() or not source.is_dir() or source.is_symlink():
        raise ValueError("Use a fresh simulator and a dedicated room cache")
    pairs, files, versions = {}, {}, set()
    for f in source.glob("room-*.json"):
        if f.is_symlink() or not f.is_file():
            raise ValueError("Expected local render data")
        data = f.read_bytes()
        room = json.loads(data)
        ident, variant, version = room["id"], room["variant"], room["version"]
        if not (type(ident) is int and ident >= 0 and type(variant) is int and variant >= -1
                and f.name == f"room-{ident}-{variant}.json"
                and len(version) == 64 and all(c in "0123456789abcdef" for c in version)
                and room["kind"] == "room" and room["roomBinding"] == 2
                and room["incomplete"] is False and room["image"]):
            raise ValueError(f"Bad render {f.name}")
        files[f.name] = data
        versions.add(version)
        pairs.setdefault(ident, {})[variant] = room
    if len(versions) != 1 or len(pairs) != 2 or any(
            len(entries) != 2 or -1 not in entries
            or max(entries) not in entries[-1]["entrances"] for entries in pairs.values()):
        raise ValueError("Expected two defaults and a captured graphics entrance for each")
    version = versions.pop()
    (lib/version).mkdir(parents=True)
    for name, content in files.items():
        (lib/version/name).write_bytes(content)
    write(lib/"catalog-0-0.json", version=version, id=0, variant=0, kind="catalog",
          rooms=[dict(id=i, name=f"Room ${i:03X}", detail="Entrance check") for i in sorted(pairs)],
          sheets=[dict(id=8, name="Sheet", detail="Offline")])
    write(art/"97.json", base=BASE, art="c"*64, pngHash="d"*64, count=4096, tiles=[0]*1024)
    (art/"ready").touch()


if __name__ == "__main__":
    target = Path(sys.argv[1]).resolve()
    if "CoreSimulator" not in target.parts or target.name != "Application Support":
        raise SystemExit("Expected a fresh Simulator app support directory")
    if len(sys.argv) == 4 and sys.argv[2] == "--rooms":
        make_rooms(target, Path(sys.argv[3]))
    elif len(sys.argv) == 4 and sys.argv[2] == "--poses":
        make_poses(target, Path(sys.argv[3]))
    elif len(sys.argv) == 3:
        sample = json.loads(Path(sys.argv[2]).read_bytes())
        if sample["link"]["host"] != "127.0.0.1":
            raise SystemExit("Only an isolated test host is allowed")
        make_project(target, **sample)
    else:
        make_project(target)
