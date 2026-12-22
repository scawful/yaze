"""Short-lived LAN onboarding and navigation for the saved project helper."""

from contextlib import contextmanager
import fcntl
import hashlib
import os
import hmac
import json
from pathlib import Path
import secrets
import subprocess
import sys
import time

PAGE = 0x61
LIFETIME = 120
OFFER = "studio-offer.json"


@contextmanager
def _offer(home):
    # The UI and the helper are separate processes. A closing window must
    # never remove a newer invitation, even if its own was already consumed.
    with (home / "studio-offer.lock").open("a") as lock:
        fcntl.flock(lock.fileno(), fcntl.LOCK_EX)
        yield home / OFFER


def invitation(home, pair):
    """Only the random invitation, host and public certificate go into the QR."""
    token = secrets.token_urlsafe(32)
    offer = dict(token=token, expires=int(time.time()) + LIFETIME)
    with _offer(home) as path:
        if path.exists() and json.loads(path.read_bytes())["expires"] <= time.time():
            path.unlink()
        with open(path, "x", opener=lambda p, flags: os.open(p, flags, 0o600)) as file:
            json.dump(offer, file)
    return dict(host=pair["host"], cert=pair["cert"], token=token)


def cancel(home, token):
    with _offer(home) as path:
        if path.exists() and json.loads(path.read_bytes())["token"] == token:
            path.unlink()


def redeem(home, authorization, pair):
    """Consume the invitation under the same lock as the QR window."""
    try:
        with _offer(home) as path:
            data = json.loads(path.read_bytes())
            if data["expires"] <= time.time():
                path.unlink()
                return None
            if not hmac.compare_digest(authorization, "Bearer " + data["token"]):
                return None
            page = json.loads((home / "Oracle" / f"{PAGE}.json").read_bytes())
            source = {field: page[field] for field in ("base", "art", "count", "tiles", "pngHash")}
            path.unlink()
            return dict(page=PAGE, source=source, token=pair["token"])
    except (OSError, ValueError, KeyError, TypeError):
        return None


def control(body):
    # The packaged helper includes the same loopback client as the command line.
    directory = Path(__file__).resolve().parent
    if not (directory / "yaze_editor_control.py").is_file():
        parent = str(directory.parent)
        if parent not in sys.path:
            sys.path.insert(0, parent)
    from yaze_editor_control import command
    port = int(os.environ.get("YAZE_EDITOR_CONTROL_PORT", "8080"))
    if not 1 <= port <= 65535:
        raise ValueError("Invalid local editor port")
    return command(port, body, timeout=6)


def workspace_items(state, version):
    """Project view IDs only. An open view may be hidden or have pending edits."""
    items = []
    views = state.get("workspace_views")
    if not isinstance(views, list):
        return items
    for view in views:
        if not isinstance(view, dict) or view.get("mode") not in ("workbench", "focused"):
            continue
        kind, ident = view.get("kind"), view.get("id")
        if type(ident) is not int or not (
                kind == "room" and 0 <= ident < 336 or kind == "sheet" and 0 <= ident < 223):
            continue
        item = dict(kind=kind, id=ident, variant=-1 if kind == "room" else 0, version=version)
        if item not in items:
            items.append(item)
        if len(items) == 12:
            break
    return items


def desktop(root, project, rom, version, area, request, conflict):
    """Expose only confirmed navigation to an already open matching document."""
    if not isinstance(request, dict) or set(request) not in ({"check"}, {"session", "key"}):
        raise ValueError()
    if "check" in request and request["check"] is not True:
        raise ValueError()
    result = control({"command": "status"})
    state = result.get("state", {})
    descriptor = (root / "project.yaze").resolve()
    active = Path(state.get("project_path") or "")
    if active.is_absolute() and active.suffix == ".yazeproj" and active.is_dir():
        active = active / "project.yaze"
    if (result.get("status") != "ok"
            or not active.is_absolute()
            or not Path(state.get("rom_path") or "").is_absolute()
            or active.resolve() != descriptor
            or Path(state["rom_path"]).resolve() != (root / "rom").resolve()
            or hashlib.sha256(rom).hexdigest() != state.get("rom_sha256")
            or type(state.get("pid")) is not int or type(state.get("session_id")) is not int
            or state["pid"] <= 0 or state["session_id"] < 0):
        raise conflict()
    expected = {k: state[k] for k in ("pid", "session_id", "project_path", "rom_path", "rom_sha256")}
    session = hashlib.sha256(json.dumps([expected, version], sort_keys=True).encode()).hexdigest()
    commands = result.get("capabilities", {}).get("commands", [])
    # Native/undocked view support is advertised only with ImGui viewports.
    # v1 workbenches can also select docked views with viewports off. Require
    # workspace state for those editors and verify the actual selected view.
    advertised = isinstance(commands, list) and "workspace.view.open" in commands
    supported = advertised or isinstance(state.get("workspace_views"), list)
    reply = dict(area=area, version=version, session=session, staged=0, navigation=supported,
                 unsaved=bool(state.get("unsaved") or state.get("rom_dirty")))
    if "check" in request:
        items = workspace_items(state, version)
        if items:
            reply["workspaces"] = items
        return reply
    if not supported or state.get("pending_action"):
        raise conflict()
    key = request["key"]
    if (not isinstance(key, dict) or set(key) != {"kind", "id", "variant", "version"}
            or request["session"] != session or key["version"] != version
            or type(key["id"]) is not int or type(key["variant"]) is not int):
        raise conflict()
    kind, ident, variant = key["kind"], key["id"], key["variant"]
    # workspace.view.open cannot select a comparison entrance or a sheet world.
    if not ((kind == "room" and 0 <= ident < 336 and variant == -1)
            or (kind == "sheet" and 0 <= ident < 0xDF and variant == 0)):
        raise conflict()
    if (root / "project.yaze").read_bytes() != project or (root / "rom").read_bytes() != rom:
        raise conflict()
    landed = control(dict(command="workspace.view.open", kind=kind, id=ident,
                          expected=expected, placement="docked", mode="workbench", focus=True))
    selected = landed.get("requested_view", {})
    after = landed.get("state", {})
    actual = after.get("workspace_views", [])
    if (landed.get("status") != "ok" or landed.get("current_id") != ident
            or selected.get("kind") != kind or selected.get("id") != ident
            or selected.get("placement") != "docked" or selected.get("mode") != "workbench"
            or any(after.get(k) != v for k, v in expected.items())
            or not any(view.get("kind") == kind and view.get("id") == ident
                       and view.get("mode") == "workbench" for view in actual)):
        raise conflict()
    return dict(reply, opened=key, workspaces=workspace_items(after, version))


def show_invitation():
    from storage import private, prepare
    prepare()
    pair = json.loads((private / "Mac.json").read_bytes())
    page = private / "Oracle" / f"{PAGE}.json"
    if not page.is_file() or not (private / "world-link.json").is_file():
        raise SystemExit("Choose the saved project helper directory with YAZE_PENCIL_HOME.")
    try:
        code = invitation(private, pair)
    except FileExistsError:
        raise SystemExit("An invitation is already open. Close it or wait two minutes.") from None
    try:
        ui = Path(__file__).with_name("StudioPair.swift")
        subprocess.run(["xcrun", "swift", str(ui)], check=True,
                       input=b"yaze-studio:" + json.dumps(code, separators=(",", ":")).encode())
    finally:
        cancel(private, code["token"])


if __name__ == "__main__":
    os.environ.setdefault("YAZE_PENCIL_HOME", str(Path.home() / "Library/Application Support/Yaze/WorldSync"))
    show_invitation()
