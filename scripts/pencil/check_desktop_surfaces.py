"""Read back a separate desktop test build without launching the game."""

import sys
from pathlib import Path

from tablet_surface_import import decode, desktop, require


def verify(root, dest, dec):
    _, expected = desktop(root, dec)
    compiled = (dest / "source-native/Roms/oos168x.sfc").read_bytes()

    def layouts(image):
        return {tuple(ids): tiles for ids, tiles in decode(image, dec)}

    require(
        layouts(expected) == layouts(compiled), "Compiled BG pixels or aliases changed"
    )
    original = (root / "rom").read_bytes()

    def ordinary(image):
        count, tables = dec._native_table_addresses(image)
        require(count == 192, "Unexpected map count")
        dictionary = dec.decode_map32_table(image)
        offset = tables["overlay"]
        return (
            image[offset : offset + 2 * count],
            [dec.decode_map16_grid(image, i, dictionary, tables) for i in range(count)],
        )

    require(
        ordinary(original) == ordinary(compiled),
        "Host assignments or ordinary terrain changed",
    )
    print(
        "Verified compiled BG layouts, aliases, host assignments and all 192 ordinary maps."
    )


if __name__ == "__main__":
    source, output, decoder = map(Path, sys.argv[1:])
    sys.path.insert(1, str(decoder.resolve()))
    import check_tile16_pins

    verify(source, output, check_tile16_pins)
