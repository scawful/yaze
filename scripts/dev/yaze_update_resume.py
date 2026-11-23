"""One-use, local macOS room handoff for Yaze's Update & Relaunch command."""
import argparse
import ctypes
import json
import os
from pathlib import Path
import re
import secrets
import stat
import struct
import subprocess
import sys
import tempfile
import time
import urllib.request


BINARY = Path("Contents/MacOS/yaze")
TTL = 60
LIBPROC = ctypes.CDLL("/usr/lib/libproc.dylib")


def process_image(pid):
    path = ctypes.create_string_buffer(4096)  # PROC_PIDPATHINFO_MAXSIZE
    if not LIBPROC.proc_pidpath(pid, path, len(path)):
        return None
    return Path(os.fsdecode(path.value))


def generations(pid):
    # Darwin's PROC_PIDUNIQIDENTIFIERINFO returns p_idversion and
    # p_orig_ppidversion. The latter survives both exec and reparenting.
    info = ctypes.create_string_buffer(56)
    if LIBPROC.proc_pidinfo(pid, 17, 0, info, len(info)) != len(info):
        return None
    return struct.unpack_from("=II", info.raw, 32)


def managed_pids(installed, oracle, root, target=None):
    bundles = [target] if target else [installed, oracle]
    executables = {(bundle / BINARY).resolve() for bundle in bundles}
    candidates = subprocess.run(["/usr/bin/pgrep", "-x", "yaze"],
                                stdout=subprocess.PIPE, text=True)
    if candidates.returncode not in (0, 1):
        raise ValueError("Could not enumerate running Yaze processes")
    for pid in map(int, candidates.stdout.split()):
        image = process_image(pid)
        if not image:
            continue
        if image in executables:
            yield pid
        elif not target and image.is_relative_to(root):
            parts = image.relative_to(root).parts
            if (len(parts) == 5 and re.fullmatch(r"[0-9a-f]{40}(?:[0-9a-f]{24})?", parts[0])
                    and Path(*parts[1:]) == Path("yaze.app") / BINARY):
                yield pid


def descriptor(path):
    path = Path(path)
    if not path.is_absolute():
        raise ValueError("The project path must be absolute")
    if path.suffix.lower() == ".yazeproj":
        path = path / "project.yaze"
    return str(path.resolve(strict=True))


def listen_port(pid, requested):
    result = subprocess.run(["/usr/sbin/lsof", "-nP", "-a", "-p", str(pid),
                             "-i4TCP", "-sTCP:LISTEN", "-Fn"],
                            stdout=subprocess.PIPE, text=True)
    ports = {int(m[1]) for m in re.finditer(r"^n127\.0\.0\.1:(\d+)$",
                                            result.stdout, re.MULTILINE)}
    if requested and requested in ports:
        return requested
    if not requested and 8080 in ports:
        return 8080
    if not requested and len(ports) == 1:
        return ports.pop()
    raise ValueError("Choose a loopback editor-control listener owned by this Yaze with --port PORT")


def snapshot(port):
    request = urllib.request.Request(
        f"http://127.0.0.1:{port}/api/v1/editor/control",
        data=b'{"command":"status"}',
        headers={"Content-Type": "application/json", "X-Yaze-Control": "1"})
    class LocalOnly(urllib.request.HTTPRedirectHandler):
        def redirect_request(self, *args):
            return None
    opener = urllib.request.build_opener(urllib.request.ProxyHandler({}), LocalOnly())
    with opener.open(request, timeout=5) as response:
        reply = json.loads(response.read(1048576))
    if (reply.get("protocol") != "yaze-editor-control/v1" or reply.get("status") != "ok" or
            reply.get("command") != "status"):
        raise ValueError("Expected a successful Yaze status reply")
    return reply["state"]


def check_state(state, pid, project, room):
    if state["pid"] != pid or state["session_count"] != 1 or len(state["sessions"]) != 1:
        raise ValueError("Room handoff requires one active Yaze project session")
    session = state["sessions"][0]
    if (session["active"] is not True or session["loaded"] is not True or
            session["session_id"] != state["session_id"]):
        raise ValueError("Cannot verify the active loaded session")
    if any(value is not False for value in (state["unsaved"], state["pending_action"],
            state["rom_dirty"], session["rom_dirty"], session["unsaved"])):
        raise ValueError("Finish or save pending edits before arming the room")
    current = descriptor(state["project_path"])
    if (descriptor(session["project_path"]) != current or
            (project and descriptor(project) != current)):
        raise ValueError("The requested project does not match the active session")
    if (not state["rom_path"] or session["rom_path"] != state["rom_path"] or
            not re.fullmatch(r"[a-f0-9]{64}", state["rom_sha256"])):
        raise ValueError("Cannot verify the loaded ROM")
    selected = state["room"]
    if type(selected) is not int or not 0 <= selected <= 0xffff:
        raise ValueError("The session has no valid dungeon room")
    if room is not None and selected != room:
        raise ValueError("The requested room does not match the selected room")
    return current, selected


def private_directory(root):
    directory = root / ".dungeon-resume"
    directory.mkdir(mode=0o700, parents=True, exist_ok=True)
    info = directory.lstat()
    if not stat.S_ISDIR(info.st_mode) or info.st_uid != os.getuid() or info.st_mode & 0o077:
        raise ValueError("Room handoff directory must be private to the current user")
    return directory


def arm(args):
    pids = list(managed_pids(args.installed, args.oracle, args.root))
    if len(pids) != 1:
        raise ValueError("Open exactly one managed Yaze instance before arming a dungeon room")
    pid = pids[0]
    directory = private_directory(args.root)
    for old in directory.glob("armed-*.json"):
        if time.time() - old.lstat().st_mtime > TTL:
            old.unlink(missing_ok=True)
    path = directory / f"armed-{pid}.json"
    path.unlink(missing_ok=True)
    identity = generations(pid)
    port = listen_port(pid, args.port)
    current, room = check_state(snapshot(port), pid, args.project, args.room)
    if not identity or not identity[0] or generations(pid) != identity:
        raise ValueError("The Yaze process changed during the request")
    record = dict(pid=pid, generation=identity[0], project=current, room=room,
                  mono=time.clock_gettime(time.CLOCK_MONOTONIC), wall=time.time())
    with tempfile.NamedTemporaryFile("w", dir=directory, delete=False) as stream:
        temp = Path(stream.name)
        try:
            json.dump(record, stream)
            stream.flush()
            os.replace(temp, path)
        finally:
            temp.unlink(missing_ok=True)
    print(f"Armed dungeon room ${room:03X} in {current}. "
          f"Click Update & Relaunch in Yaze within {TTL} seconds.")


def matches(record, args):
    return (record["pid"] == args.pid and record["project"] == descriptor(args.project)
            and 0 <= time.clock_gettime(time.CLOCK_MONOTONIC) - record["mono"] <= TTL
            and 0 <= time.time() - record["wall"] <= TTL)


def consume(args):
    directory = args.root / ".dungeon-resume"
    path = directory / f"armed-{args.pid}.json"
    if not path.exists():
        return
    directory = private_directory(args.root)
    # rename() claims the record once, even for concurrent updater invocations.
    claimed = directory / f"consuming-{secrets.token_hex(16)}.json"
    try:
        path.rename(claimed)
    except FileNotFoundError:
        return
    try:
        record = json.loads(claimed.read_text())
        updater = generations(args.updater_pid)
        # The native editor forks the helper before Quit(). A recycled PID or
        # another shell cannot satisfy the original parent's kernel generation.
        if (not matches(record, args) or generations(args.pid) is not None or
                not updater or updater[1] != record["generation"]):
            raise ValueError("Expired or mismatched dungeon handoff; reopening the project only")
        print(record["room"])
    finally:
        claimed.unlink(missing_ok=True)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("installed", type=Path)
    parser.add_argument("oracle", type=Path)
    parser.add_argument("root", type=Path)
    sub = parser.add_subparsers(dest="command", required=True)
    running = sub.add_parser("running")
    running.add_argument("target", nargs="?", type=Path)
    a = sub.add_parser("arm")
    a.add_argument("--project")
    a.add_argument("--port", type=int)
    a.add_argument("--room", type=int)
    c = sub.add_parser("consume")
    c.add_argument("pid", type=int)
    c.add_argument("project")
    c.add_argument("updater_pid", type=int)
    args = parser.parse_args()
    args.root = args.root.resolve()
    if args.command == "running":
        return int(any(managed_pids(args.installed, args.oracle, args.root, args.target)))
    {"arm": arm, "consume": consume}[args.command](args)
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (OSError, ValueError, TypeError, KeyError, RuntimeError) as error:
        sys.exit(f"Room handoff: {error}")
