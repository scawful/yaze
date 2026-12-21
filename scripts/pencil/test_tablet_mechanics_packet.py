"""Synthetic native reader results for the Swift mechanics regression test."""
import json
from tablet_mechanics import mechanics

actors = [dict(index=i, coordinate_space="room_tile16", subtype=i, layer=0, key_drop=i)
          for i in range(2)]
stair = dict(x=7, y=3, status="resolved", slot=0, arrival_plane=1,
             destination_source="vanilla_header", destination_room="0x101")
route = dict(kind="stair", target=257, source="vanilla_header", door=-1, slot=0)
route["from"] = 287
info = dict(room_id=287, properties=dict(is_dark=False, palette=70),
            sprites=actors, collision_overrides=[0, 4095 * 256 + 135],
            doors=[dict(index=0, type_id="0x83", is_expanded_door=True,
                        expanded_door_slug="portal", minecart_portal=True,
                        compiled_in_rom=True, base_behavior="0x00")],
            staircase_resolution=dict(layout_loaded=True, objects=[stair]),
            room_links=[route, dict(route, kind="warp_tag", slot=1, source=None),
                        dict(route, kind="door", slot=-1, door=0),
                        dict(route, kind="header_only", slot=3),
                        dict(route, kind="holewarp", slot=-1, source="ooss_override"),
                        dict(route, kind="stair", slot=2, target=258),
                        dict(route, kind="door", slot=-1, door=2, target=286),
                        dict(route, kind="door", slot=-1, door=2, **{"from": 286})])
result = mechanics(info)
assert result["expanded"][0]["type"] == 131
assert result["flags"][1]["drop"] == 1
info["staircase_resolution"]["custom_collision"] = True
assert mechanics(info)["stairs"][0]["target"] is None
assert mechanics(dict(info, sprites=[{}]))["flags"] is None
print(json.dumps(result))
