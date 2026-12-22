#!/bin/bash
# Synthetic compiler snapshot -> native export double -> Swift decoder and Tile8 lookup.
set -eu
cd "$(dirname "$0")/../.."
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
PYTHONPATH="${SPRITE_HOST_DIR:-scripts/pencil}:scripts/pencil" python3 -B - "$tmp" <<'PY'
import json, sys
from pathlib import Path
from PIL import Image
from tablet_sprite_studio import art, directory, poses, sheet_choices
root=Path(sys.argv[1])
def write(path, value):
    file=root/path
    file.parent.mkdir(parents=True, exist_ok=True)
    file.write_text(json.dumps(value) if isinstance(value,dict) else value)
source="""!SPRID = $07
Test_Main:
.WalkLeft
 %PlayAnimation(0, 1, 12)
 ; %PlayAnimation(1, 0, 8)
Test_Draw:
{
.start_index
 db 0,1
.nbr_of_tiles
 db 0,0
.x_offsets
 dw $FFF8,0
.y_offsets
 dw 0,-1
.chr
 db $00,$02
.properties
 db $01,$C7
.sizes
 db 0,2
}
"""
rule=dict(id='0x07',kind='static_sheet',allowed_sheets=['0x8e'],slot=0)
write('Sprites/Enemies/Test.asm',source)
write('Data/qa/sprite_requirements.json',dict(schema='oracle.sprite_requirements.v1',sprites=[rule]))
write('Data/sprite_catalog.json',dict(format='oracle_sprite_catalog_v1',sprites={
    f'${i:02X}':dict(primary_name='Example',group=g) for i,g in enumerate(['Followers','Items','Bosses','Custom'])}))
write('Data/npcs/npc_roster.json',dict(format='oracle_npc_roster_v1',schema_version=1,
    npcs=[dict(sprite_id='$30',subtype=3,npc_id='Town',message_ids=['0x0210'])]))
assert sheet_choices(rule)==dict(slot=0,sheets=[142])
assert sheet_choices(dict(rule,allowed_sheets=[142,143]))==dict(slot=0,sheets=[142,143])
assert sheet_choices(dict(rule,allowed_sheets=[247]))==dict(slot=0,sheets=[247])
for changed in [dict(alt_slot=0),dict(overrides=[{}]),dict(kind="dynamic_vram"),dict(slot=4),
                dict(allowed_sheets=[142,142]),dict(allowed_sheets=[None]),dict(allowed_sheets=[255])]:
    assert sheet_choices(dict(rule,**changed)) is None
rows=directory(root)
assert next(r for r in rows if r["sprite"]==7)["candidates"]==dict(slot=0,sheets=[142])
assert {r['category'] for r in rows}=={'Enemies','NPCs','Items','Bosses','Followers','Custom'}
assert rows[-1]['messages']==[528] and rows[-1]['pose'] is None
for bad in [dict(overrides=[{}]),dict(allowed_sheets=[142,143]),dict(allowed_sheets=[223]),dict(slot=1)]:
    assert poses(source,dict(rule,**bad))['frames'][1][0]['sheet'] is None
assert poses(source.replace('db 0,2','db 0,3'),rule) is None
assert not poses(source.replace('0, 1, 12','0, 3, 12'),rule)['clips']
def inspect(*args):
    if args[0] == "palette-get-colors":
        # Legacy reader without palette support.
        return {}
    assert args[:3]==('gfx-export','--sheet=0x8E','--palette=room-sprite:0x56:3')
    img=Image.new('P',(128,32))
    img.putpalette(bytes(range(24)))
    img.putpixel((31,15),5)
    img.save(args[3][6:])
    return dict(sheet='0x8E',palette_half='high (columns 8-15)')
def save(kind,id,variant,**extra):
    write(kind+'.json',dict(kind=kind,version='a'*64,id=id,variant=variant,**extra))
save('sprites',0,0,directory=rows)
save('spriteArt',142,86*8+3,**art(inspect,root,142,86*8+3))
import world_sync
def grayscale(*args):
    image=Image.open(root/'sprite.png')
    image.save(args[3][6:])
    return dict(sheet='0x8E')
save('sheet',142,0,**world_sync.library_preview(grayscale,root,'sheet',142,0))
if hasattr(world_sync,'tablet_sprite_studio'):
    from unittest.mock import Mock, patch
    # Exercise patched request dispatch without native tools, project or ROM writes.
    host=root/'host'
    host.mkdir()
    for child in ['Data','Sprites']:
        (host/'compiler-source').mkdir(exist_ok=True)
        (root/child).rename(host/'compiler-source'/child)
    def reply(kind,ident,variant):
        request=dict(kind=kind,id=ident,variant=variant,version='a'*64)
        return world_sync.library_reply(host,host,b'',b'',dict(code_folder='compiler-source'),'a'*64,0,request)
    with patch.object(world_sync,'prepare_native',return_value=Mock(read_bytes=lambda:b'')), \
         patch.object(Path,'read_bytes',return_value=b''), \
         patch.object(world_sync,'run_native',side_effect=lambda tmp,src,*args:inspect(*args)):
        assert reply('sprites',0,0)['directory']==rows
        assert reply('spriteArt',142,691)['spriteArt']['half'].startswith('high')
        for ident,variant in [(223,0),(142,-2),(142,2688)]:
            try:
                reply('spriteArt',ident,variant)
            except ValueError:
                continue
            raise AssertionError('unexpected host request accepted')
    print('OK host request routing and invalid window guards')
PY
{
  sed -n '/^struct TabletLibraryKey:/,/^}/p; /^struct TabletLibraryData:/,/^}/p' src/ios/iOS/TabletProjectLibrary.swift
  cat src/ios/iOS/TabletSpriteStudio.swift
  cat <<'SWIFT'
let revision=String(repeating:"a",count:64)
func read(_ name:String, _ dir:String) throws -> Data {
  try Data(contentsOf:URL(fileURLWithPath:dir).appendingPathComponent(name+".json"))
}
let decoder=JSONDecoder()
let folder=CommandLine.arguments[1]
let directory=try decoder.decode(SpriteStudioPacket.self,from:read("sprites",folder))
precondition(directory.matches(.init(kind:"sprites",id:0,variant:0,version:revision)))
let pose=directory.directory!.first(where:{$0.sprite==7})!.pose!
precondition(pose.clips.count==1 && pose.clips[0].facing=="Left" && pose.frames[0][0].x == -8)
let frame=pose.frames[1]
precondition(frame.map(\.tile)==[19,18,3,2])
let key=SpriteStudioPacket.key(frame[0],room:86,row:nil,version:revision)!
let data=try read("spriteArt",folder)
let sheet=try decoder.decode(SpriteStudioPacket.self,from:data)
precondition(sheet.matches(key))
precondition(!sheet.matches(SpriteStudioPacket.key(frame[0],room:86,row:2,version:revision)!))
precondition(!sheet.matches(SpriteStudioPacket.key(frame[0],room:86,row:nil,version:"old")!))
let art=sheet.spriteArt!
let export=try decoder.decode(TabletLibraryData.self,from:read("sheet",folder))
precondition(export.matches(.init(kind:"sheet",id:key.id,variant:0,version:key.version)))
precondition(export.sheetDigest==art.digest && export.window=="global")
let offset=frame[0].offset(0,0)
precondition(offset==1951 && art.indices[offset]==5 && art.colors[5]==0x0f1011)
precondition(art.half=="high (columns 8-15)")
var corrupt=try JSONSerialization.jsonObject(with:data) as! [String:Any]
var inner=corrupt["spriteArt"] as! [String:Any]
inner["digest"]="bad"
corrupt["spriteArt"]=inner
let invalid=try decoder.decode(SpriteStudioPacket.self,from:JSONSerialization.data(withJSONObject:corrupt))
precondition(!invalid.matches(key))
print("OK synthetic WalkLeft frame 1, Tile8 $13, sheet $8E, row 3 high, ink 5, RGB #0F1011")
if CommandLine.arguments.count>2 {
  let dir=CommandLine.arguments[2]
  let room=try decoder.decode(TabletLibraryData.self,from:read("room",dir))
  let dialogue=try decoder.decode(TabletLibraryData.self,from:read("dialogue",dir))
  precondition(room.version==dialogue.version && !room.actors!.isEmpty)
  let ids=Set(dialogue.messages!.map(\.id))
  let found=dialogue.spriteLinks!.filter { ids.contains($0.message) }
  precondition(!found.isEmpty)
  print("Saved",room.version.prefix(12),"room",room.id,"actors",room.actors!.count,"resolved script references",found.count,"of",dialogue.spriteLinks!.count)
}
SWIFT
} > "$tmp/main.swift"
xcrun swiftc "$tmp/main.swift" -o "$tmp/check"
"$tmp/check" "$tmp" "$@"
