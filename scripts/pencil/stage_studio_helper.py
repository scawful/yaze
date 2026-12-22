"""Assemble a new, unregistered WorldSync helper from a verified existing release."""
import argparse
import hashlib
import os
from pathlib import Path
import shutil
import stat
import subprocess
import sys
import tempfile


def digest(file):
    return hashlib.sha256(file.read_bytes()).hexdigest()


def stage(base, output, renderer=None):
    if output.exists() or output.is_symlink() or output.is_relative_to(base):
        raise ValueError("Choose a new folder outside the running helper")
    mac = base / "mac"
    files = {f.relative_to(base): f for f in mac.rglob("*") if f.is_file()}
    expected = {}
    for line in (base / "mac.sha").read_text().splitlines():
        checksum, name = line.split("  ", 1)
        expected[Path(name)] = checksum
    if files.keys() != expected.keys() or any(
            source.is_symlink() or not source.resolve().is_relative_to(mac)
            or source.stat().st_mode & (stat.S_IWGRP | stat.S_IWOTH)
            or digest(source) != expected[name] for name, source in files.items()):
        raise ValueError("The base helper does not match its manifest")
    if renderer is not None:
        # An older project helper may predate the construction catalog.
        # Pin the supplied local z3ed into this new release only.
        key = Path("mac/.local/yaze/daily/current/z3ed")
        if (key not in files or not renderer.is_file() or not os.access(renderer,os.X_OK)
                or renderer.stat().st_mode & (stat.S_IWGRP | stat.S_IWOTH)):
            raise ValueError("Choose a trusted executable z3ed build")
        files[key] = renderer
    script = Path(__file__).resolve().parent
    for name in ("world_sync.py", "world_host.py", "tablet_sprite_studio.py", "studio_link.py", "StudioPair.swift"):
        files[Path("mac/bin") / name] = script / name
    files[Path("mac/bin/yaze_editor_control.py")] = script.parent / "yaze_editor_control.py"
    output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=output.parent) as tmp:
        package = Path(tmp) / "release"
        for rel, source in files.items():
            dest = package / rel
            dest.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(source, dest)
            dest.chmod(0o700 if rel.name == "z3ed" else 0o600)
        (package / "mac.sha").write_text("".join(
            f"{digest(package / name)}  {name}\n" for name in sorted(files)))
        (package / "launch.py").write_text(
            'from pathlib import Path\n'
            'import runpy, sys\n'
            'sys.path.insert(0, str(Path(__file__).resolve().parent / "mac"))\n'
            'from runtime import configure\n'
            'host, _ = configure(Path(sys.argv[1]))\n'
            'runpy.run_path(host.__file__,run_name="__main__")\n')
        shutil.copyfile(script / "Pair Yaze.command", package / "Pair Yaze.command")
        (package / "Pair Yaze.command").chmod(0o700)
        # Verify the manifest and imports without registering a service or binding a socket.
        check = ('from pathlib import Path; import sys; sys.path.insert(0,sys.argv[1]); '
                 'import runtime; runtime.configure(Path(sys.argv[2])); import studio_link, yaze_editor_control')
        subprocess.run([sys.executable, "-I", "-B", "-c", check, str(package/"mac"), str(Path(tmp)/"data")],
                       check=True)
        package.rename(output)


if __name__ == "__main__":
    os.umask(0o077)
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("base", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--renderer", type=Path, help="Local z3ed with dungeon construction metadata")
    args = parser.parse_args()
    stage(args.base.resolve(), args.output.absolute(), args.renderer)
