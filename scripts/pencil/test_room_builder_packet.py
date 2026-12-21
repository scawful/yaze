"""Exercise the isolated packet adapter without starting a service."""
import ast
from pathlib import Path
import subprocess


class Conflict(Exception):
    pass


def test_packet():
    root = Path(__file__).resolve().parents[2]
    source = root / "scripts/pencil/world_sync.py"
    code = source.read_bytes()
    if b"def construction_packet(" not in code:
        code = subprocess.check_output(
            ["patch", "-s", "-o", "-", str(source)],
            input=Path(__file__).with_name("room_builder_packet.patch").read_bytes())
    module = ast.parse(code)
    module.body = [node for node in module.body if isinstance(node, ast.FunctionDef)
                   and node.name == "construction_packet"]
    scope = {"Conflict": Conflict}
    exec(compile(module, "world_sync.py", "exec"), scope)
    adapt = scope["construction_packet"]
    assert adapt({}, {}, []) is None
    arch = dict(coordinate_space="room_tile8", stream_layer=2, stream_index=0,
                size=1, object_id="0x0F7", x=3, y=4, stream_options=0,
                stream_both=False, stream_valid=True, is_expanded=True,
                name_source="expanded_object_catalog", expanded_id="0x002",
                expanded_flags=0, expanded_slug="kalyxo.paired_arch",
                param_name="lower")
    info = dict(objects=[arch], construction_catalog=[dict(id=2, family="expanded")])
    render = dict(wall_profile_source="project_wall_kit",
                  wall_kit_profile=dict(profile_id=7, kit_name="Test"))
    result = adapt(info, render, [arch])
    row = result["rows"][0]
    assert (row["index"], row["layer"], row["size"], row["expanded"],
            row["parameter"], result["kit"]) == (0, 2, 1, 2, "lower", 7)
    for changes in [dict(stream_layer=3), dict(stream_index=1), dict(size=-1)]:
        try:
            adapt(dict(info, objects=[dict(arch, **changes)]), render, [arch])
        except Conflict:
            continue
        raise AssertionError(changes)


if __name__ == "__main__":
    test_packet()
    print("Construction packet, legacy fallback and invalid record checks passed")
