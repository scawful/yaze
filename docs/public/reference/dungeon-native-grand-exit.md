# Room-specific native Grand Exit drawing

A wall kit can retain its custom doors, stairs and wall art while selected rooms
use the ROM's original south Fancy Exit drawing. In the owning kit JSON:

```json
{
  "door_frames": {
    "json": "stone_door_frames.json",
    "native_grand_exit_rooms": ["056"]
  }
}
```

Room strings are hexadecimal; integer values are numeric room IDs. The list must
contain unique rooms assigned to this kit by the project's wall-profile routing.
Invalid or foreign room IDs fail resolution. Only `ResolveForRoom` applies the
selection: profile/kit inspection retains the complete shared frame definition.
The selection clears only the south Grand Exit override. It does not change room
objects, geometry, other door patterns, stairs, palettes or shared graphics.

Compiled render metadata uses `WSR4`, retaining the 63-byte `WSR3` header and the
outer `WKPM` version 1. After the DFR1 style records and zero terminator, skip the
optional APR1 magic, byte count and style bytes. The next three bytes are a
mandatory little-endian LoROM pointer to an `NGX1` descriptor: four magic bytes,
a little-endian 16-bit room count, then that many 16-bit room IDs. Zero count is
valid; duplicate/out-of-range IDs, invalid pointers, bad magic and spans crossing
a mapped bank fail resolution. The descriptor must fit wholly within a LoROM
mapped bank. WSR1/2/3 remain readable and do not interpret the new pointer.

Verify the selected room and another room sharing the kit in both project-source
and compiled rendering. A visual preview alone does not prove normal entrance
collision, camera behavior or a successful Save/Build/Test cycle.
