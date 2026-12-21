"""Read the active saved OOSV dictionary and render local iPad study sources."""
import base64
import json
import struct
from pathlib import Path


def decode(rom, dec):
    head = 0x2EE000
    if rom[head:head+16] != bytes.fromhex("4f4f5356010010009000080003005941"):
        raise ValueError("Expected authored OOSV v1")
    high, low = (dec.snes_to_pc(dec.read_u24(rom,head+i)) for i in (16,20))
    if (high,low) != (head+32,head+80):
        raise ValueError("Unexpected OOSV tables")
    dictionary = dec.decode_map32_table(rom)
    groups = {}
    for slot in range(16):
        if not rom[head+0x87+8*slot] & 1:
            continue
        pair = tuple(dec.snes_to_pc(dec.read_u24(rom,t+slot*3)) for t in (high,low))
        if not all(head+256 <= ptr < head+0x1c00 for ptr in pair):
            raise ValueError("Invalid stream pointer")
        groups.setdefault(pair,[]).append(slot+144)
    for pair, aliases in groups.items():
        streams = [dec.lz2_decompress_ow(rom,ptr,max_output=256) for ptr in pair]
        if not all(len(s)==256 for s in streams):
            raise ValueError("Incomplete overlay")
        tiles = [0]*1024
        for index,(h,l) in enumerate(zip(*streams)):
            tl,tr,bl,br = dictionary[h*256+l]
            pos = (index//16)*64+(index%16)*2
            tiles[pos:pos+2] = [tl,tr]
            tiles[pos+32:pos+34] = [bl,br]
        if not all(0 <= tile < 4096 for tile in tiles):
            raise ValueError("Invalid Tile16")
        yield aliases,tiles


def export(ws, dec, home, root, rom, config, version, anchor, dest):
    count,tables = dec._native_table_addresses(rom)
    if count != 192:
        raise ValueError("Unexpected map count")
    # Prefer a known representative host. $9C is unassigned, with a
    # deliberately labeled fallback for its preview palette only.
    preferred = {0x93:0x88,0x94:0x87,0x95:4,0x96:0xb2,0x97:0x80,
                 0x9c:0x9c,0x9e:0x18,0x9f:0x1e}
    layouts = []
    for aliases,tiles in decode(rom,dec):
        hosts = [page for page in range(count) if page not in aliases and
                 struct.unpack_from('<H',rom,tables['overlay']+2*page)[0] in aliases]
        key = next(a for a in aliases if a in preferred)
        preview = preferred[key]
        if hosts and preview not in hosts:
            preview = hosts[0]
        _, atlas = ws.saved_page(home,root,preview,rom,config,dec)
        print(hex(key),aliases,preview,len(set(tiles)),flush=True)
        layouts.append(dict(source=key,aliases=aliases,hosts=hosts,preview=preview,
                            tiles=tiles,atlas=base64.b64encode(atlas).decode()))
    if len(layouts)!=8 or {s['source'] for s in layouts} != set(preferred):
        raise ValueError("Review OOSV aliases before exporting")
    # M1 slot zero uses the light world with the exact $00 look. A page
    # override would leak donor-specific Tile16 into the global nest atlas.
    look = rom[tables["gfx"]:tables["gfx"]+8] + bytes(
        rom[tables[key]] for key in ("main_palette", "palette_set", "animated"))
    _, _, entries = dec.lnl.read_native_directory(rom, experimental_page_tile16=True)
    address, size = entries[413]
    start = dec.snes_to_pc(address)
    local = dec.lnl.decode_page_tile16(rom[start:start+12*size], count)
    if look != bytes.fromhex("3A3B3CFF534DFF5B00025B") or any(area == 0 for area, _ in local):
        raise ValueError("Review Minish nest graphics before exporting")
    _, nest = ws.saved_page(home,root,0,rom,config,dec)
    # Keep 911 identity and the planning atlas for other slots.
    _, atlas = ws.saved_page(home,root,0x93,rom,config,dec)
    payload = dict(version=version,anchor=anchor,overlays=sorted(layouts,key=lambda s:s['source']),
                   nestAtlas=base64.b64encode(nest).decode(),
                   minishPreview=base64.b64encode(atlas).decode())
    dest=Path(dest)
    dest.mkdir(exist_ok=True)
    (dest/'surfaces.json').write_text(json.dumps(payload,separators=(',',':')))
    (dest/'Contents.json').write_text(json.dumps(dict(data=[dict(idiom="universal",filename="surfaces.json")],info=dict(author="xcode",version=1))))


def main():
    """Use the same isolated renderer and saved project as the paired helper."""
    import argparse
    import hashlib
    import sys
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--runtime',type=Path,required=True,help="Paired Mac release containing runtime.py")
    parser.add_argument('--workspace',type=Path,required=True,help="Paired WorldSync data directory")
    parser.add_argument('--output',type=Path,required=True,help="WorldSurfaces.dataset directory")
    args = parser.parse_args()
    sys.path.insert(0,str(args.runtime.resolve()))
    from runtime import configure
    home = args.workspace.resolve()
    _, ws = configure(home)
    import check_tile16_pins as dec
    link = json.loads((home/'world-link.json').read_bytes())
    root = Path(link['path']).resolve()
    project = (root/'project.yaze').read_bytes()
    config = dict(line.split('=',1) for line in project.decode().splitlines() if '=' in line)
    rom = (root/'rom').read_bytes()
    if (config.get('project_id') != link['project'] or config.get('role') != 'dev'
            or config.get('expected_hash') != hashlib.sha1(rom).hexdigest()):
        raise ValueError('Check the saved Mac project before exporting')
    anchor = json.loads((home/'Oracle/0.json').read_bytes())['base']
    export(ws,dec,home,root,rom,config,ws.digest(project+rom),anchor,args.output)


if __name__ == '__main__':
    main()
