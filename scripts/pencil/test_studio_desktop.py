"""Optional integration check with a private, windowless desktop Yaze and a copied ROM."""
import argparse
import contextlib
import hashlib
import json
import os
from pathlib import Path
import socket
import subprocess
import tempfile
import time
from unittest.mock import patch
from urllib.error import URLError

import studio_link
import world_sync


@contextlib.contextmanager
def editor_session(home, executable, source):
    """Only route requests to the new, verified process. Never attach to a user's session."""
    bundle = home / "Studio.yazeproj"
    for folder in (home / "appdata", home / "documents", home / "tmp", home / "config"):
        folder.mkdir()
    if source.is_dir():
        from studio_ui_fixture import copy_project
        fields = copy_project(source,bundle)
        project_id = fields["project_id"]
        descriptor = (bundle / "project.yaze").read_bytes()
        rom = (bundle / "rom").read_bytes()
    else:
        bundle.mkdir()
        rom = source.read_bytes()
        project_id = "studio-private"
        descriptor = (
            "[project]\nname=Studio\nproject_id=studio-private\n"
            "[rom]\nrole=dev\nexpected_hash=" + hashlib.sha1(rom).hexdigest() +
            "\n[files]\nrom_filename=rom\ncode_folder=compiler-source\nrom_backup_folder=backups\n"
        ).encode()
        (bundle / "project.yaze").write_bytes(descriptor)
        (bundle / "rom").write_bytes(rom)
        (bundle / "compiler-source").mkdir()
    (home / "world-link.json").write_text(json.dumps(dict(path=str(bundle), project=project_id)))
    with socket.socket() as temp:
        temp.bind(("127.0.0.1", 0))
        port = temp.getsockname()[1]
    args = [str(executable), "--headless", "--editor_control", f"--api_port={port}",
            f"--rom_file={bundle}", f"--log_file={home / 'editor.log'}"]
    environment = dict(PATH=os.environ["PATH"], HOME=str(home), CFFIXED_USER_HOME=str(home),
                       YAZE_APP_DATA_DIR=str(home / "appdata"), YAZE_USER_DOCUMENTS_DIR=str(home / "documents"),
                       XDG_CONFIG_HOME=str(home / "config"), TMPDIR=str(home / "tmp"),
                       YAZE_SKIP_GLOBAL_SETTINGS="1")
    with (home / "out.log").open("wb") as output, patch.dict(os.environ, YAZE_EDITOR_CONTROL_PORT=str(port)):
        child = subprocess.Popen(args, cwd=home, env=environment, stdin=subprocess.DEVNULL,
                                 stdout=output, stderr=subprocess.STDOUT, start_new_session=True)
        try:
            deadline = time.monotonic() + 50
            while True:
                if child.poll() is not None or time.monotonic() > deadline:
                    raise RuntimeError(f"Private headless editor did not start (exit {child.poll()})")
                try:
                    status = studio_link.control({"command": "status"})
                except (URLError, TimeoutError):
                    time.sleep(0.25)
                    continue
                state = status.get("state", {})
                if state.get("pid") != child.pid:
                    raise RuntimeError("The disposable port is not owned by this editor")
                if state.get("rom_path"):
                    break
                time.sleep(0.25)
            assert Path(state["rom_path"]).resolve() == bundle / "rom"
            assert state["rom_sha256"] == world_sync.digest(rom)
            assert isinstance(state.get("workspace_views"), list)
            yield world_sync.digest(descriptor + rom)
            assert child.poll() is None
            state = studio_link.control({"command": "status"})["state"]
            assert state["pid"] == child.pid and not state["unsaved"] and not state["rom_dirty"]
            assert (bundle / "rom").read_bytes() == rom
            assert (bundle / "project.yaze").read_bytes() == descriptor
        except Exception:
            for log in ("out.log", "editor.log"):
                if (home / log).is_file():
                    print((home / log).read_text(errors="replace")[-1200:])
            raise
        finally:
            if child.poll() is None:
                child.terminate()
                try:
                    child.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    child.kill()
                    child.wait(timeout=5)
            # An interrupted headless process can leave an activity record in /tmp.
            marker = Path(f"/tmp/yaze-{child.pid}.status")
            if marker.is_file() and not marker.is_symlink():
                record = json.loads(marker.read_bytes())
                if record.get("pid") == child.pid and record.get("active_rom") == str(bundle / "rom"):
                    marker.unlink()


def check(executable, source):
    with tempfile.TemporaryDirectory() as scratch:
        home = Path(scratch).resolve()
        (home / "Oracle").mkdir()
        anchor = "a" * 64
        (home / "Oracle/97.json").write_text(json.dumps(dict(base=anchor)))

        def request(**payload):
            return world_sync.sync(home, 97, dict(anchor=anchor, desktop=payload))

        with editor_session(home, executable, source) as version:
            status = request(check=True)
            assert status["version"] == version and status["navigation"]
            for kind, ident, variant in (("room", 75, -1), ("sheet", 142, 0), ("room", 54, -1)):
                key = dict(kind=kind, id=ident, variant=variant, version=version)
                assert request(session=status["session"], key=key)["opened"] == key
                updated = request(check=True)
                assert updated["session"] == status["session"] and key in updated["workspaces"]
                if kind == "room":
                    assert studio_link.control(dict(command="status"))["state"]["room"] == ident
                print("Headless Yaze confirmed %s $%02X" % (kind, ident), flush=True)
        print("Private project and ROM unchanged. Owned editor stopped.")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("editor", type=Path, help="Headless-capable Yaze executable")
    parser.add_argument("rom", type=Path, help="Local ROM or portable test project to copy")
    args = parser.parse_args()
    check(args.editor.resolve(), args.rom.resolve())
