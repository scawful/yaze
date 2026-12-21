"""Focused host test with the checkout's native masks and camera formulas."""
import json
from pathlib import Path
import subprocess
import tempfile
from tablet_route_packet import project, room_routes, validated_starts

root = Path(__file__).resolve().parents[2]
def extract(path, start):
    text = (root / path).read_text()
    i = text.index(start)
    return text[i:text.index("\n}", i)+2]


def parity(directory):
    source = r'''
#include <iostream>
#include <algorithm>
#include "zelda3/dungeon/minecart_object_semantics.h"
#include "app/editor/dungeon/dungeon_entrance_camera.h"
using namespace yaze::zelda3;
namespace yaze::editor {
int AlignDown8(int i) { return i & ~7; }
''' + extract("src/app/editor/dungeon/dungeon_entrance_camera.cc",
              "DungeonEntranceCameraDerived DeriveDungeonEntranceCamera(") + '\n}\n' + extract(
    "src/zelda3/dungeon/minecart_route_model.cc",
    "std::pair<uint8_t, uint8_t> MinecartSwitchTileStatePorts(") + r'''
int main() {
 for(int t=176;t<=190;t++) std::cout << t << " " << +MinecartCollisionTileDirMask(t) << "\n";
 for(int t=208;t<=211;t++) {
   auto [a,b]=MinecartSwitchTileStatePorts(t);
   std::cout << t << " " << +a << " " << +b << "\n";
 }
 for(int room:{0,0xA6,0x104,0x127}) for(int x:{0,127,255,256,511}) for(int y:{0,127,255,256,511}) {
   int px=(room%16)*512+x, py=(room/16)*512+y;
   auto v=yaze::editor::DeriveDungeonEntranceCamera(room,px,py);
   std::cout << room<<" "<<px<<" "<<py<<" "<<v.camera_x<<" "<<v.camera_y<<" "<<v.trigger_x
             <<" "<<v.trigger_y<<" "<<+v.quadrant;
   for(auto n:v.boundaries) std::cout<<" "<<+n;
   std::cout<<"\n";
 }
}
'''
    (directory/"native.cc").write_text(source)
    subprocess.run(["clang++", "-std=c++20", "-Isrc", directory/"native.cc", "-o", directory/"native"], check=True)
    (directory/"expected").write_bytes(subprocess.check_output([directory/"native"]))


def entrance(room, entry):
    x, y = room%16*512, room//16*512
    return dict(room_id=hex(room), entrance_id=hex(entry), is_spawn_point=False,
                position=dict(x=x+311, y=y+277), camera=dict(x=x, y=y+16, trigger_x=127, trigger_y=135),
                properties=dict(scrolling="0x02", scroll_quadrant="0x00"),
                camera_boundaries=dict.fromkeys("qn fn qs fs qw fw qe fe".split(), "00"))


def actor(code, x, y, sub=0):
    return dict(sprite_id=hex(code), x=x, y=y, subtype=sub, layer=0)


def collision(room, grid):
    return dict(room_id=room, status="success", tiles=[
        dict(x=i%64, y=i//64, tile=hex(v), override_present=True) for i,v in grid.items()])


def starts_test():
    report = dict(status="pass", issue_count=0, compiled_track_count=32,
                  rom_sha256="a"*64, symbols_sha256="b"*64, tracks=[
                      dict(track=i,status="disabled",start=dict(room=0)) for i in range(32)])
    report["tracks"][4] = dict(track=4,status="pass",start=dict(room=36,x=2064,y=1040),
                               initial_match_count=1,stop_samples=[dict(layer=0,collision=185)])
    assert validated_starts(report,"a"*64,"b"*64)==[dict(route=4,room=36,x=2064,y=1040)]
    for bad in [dict(symbols_sha256="c"*64),dict(rom_sha256="c"*64),dict(status="fail"),
                dict(tracks=report["tracks"][:31])]:
        try:
            validated_starts(dict(report,**bad),"a"*64,"b"*64)
        except ValueError:
            continue
        raise AssertionError("invalid start provenance accepted")
    print("PASS compiled start table adapter, mismatched symbols, ROM, partial and failed report refusal")


def packet_tests(d):
    starts_test()
    room = 0x24
    info = dict(room_id=room, sprites=[actor(0xA3, 1, 1, 4)])
    grid = {130:185,132:176,134:186}
    native = dict(rooms=[dict(room_id=hex(room), tablet=dict(
        rails=[dict(cell=i, tile=v, layer=0) for i,v in grid.items()], blocked=[], joins=[]))])
    home = dict(route=4, room=room, x=2064, y=1040)
    remote = dict(route=7, room=1, x=512, y=0)
    col = collision(room, grid)
    frame = entrance(room, 12)
    packet = project(info, 12, col, native, frame, [entrance(room+1,13)], [home,remote])[0]
    assert project(info, 12, col, native, entrance(room+1,12))[0]["camera"] is None
    answers = {"dungeon-get-entrance":frame, "dungeon-list-custom-collision":{"Dungeon Custom Collision":col},
               "dungeon-minecart-route":{"Minecart Route Network":native}}
    assert room_routes(lambda cmd,*args:answers[cmd],info,12)[0]["tiles"] == grid
    assert room_routes(lambda *args:{},dict(room_id=3,sprites=[]),-1) == []
    def inspect(cmd,*args):
        if cmd=="dungeon-get-entrance" and args==("--entrance=0xD",):
            return entrance(room+1,13)
        return answers[cmd]
    proof=room_routes(inspect,info,12,transitions=[(room+1,13),(room+1,14),(room+2,15)])
    assert proof[0]["adjacent"] == packet["adjacent"]
    pipe = {y*64+x:176 for x in range(16,46) for y in range(47,50)}
    for y in [48,49]:
        for x in [16,45]: pipe[y*64+x]=190
        for x in [15,46]: pipe[y*64+x]=0
    a6 = project(dict(room_id=166,sprites=[actor(176,10,24),actor(177,20,24)]),-1,collision(166,pipe))[0]
    assert a6["kind"]=="pipeA6" and not a6["resolved"]
    (d/"packets").write_text(json.dumps([packet,a6]))
    print("PASS direct camera, explicit adjacent arrival, donor rejection and optional route fallback")


def main(d):
    packet_tests(d)
    parity(d)
    swift="src/ios/iOS/TabletRouteStudio.swift"
    subprocess.run(["swiftc","-parse-as-library",swift,"scripts/pencil/TabletRouteTests.swift","-o",d/"test"],check=True)
    subprocess.run([d/"test",d],check=True)
    sdk=subprocess.check_output(["xcrun","--sdk","iphonesimulator","--show-sdk-path"],text=True).strip()
    subprocess.run(["swiftc","-typecheck","-target","arm64-apple-ios17.0-simulator","-sdk",sdk,swift],check=True)
    print("PASS isolated iOS typecheck")

if __name__=="__main__":
    with tempfile.TemporaryDirectory() as tmp:
        main(Path(tmp))
