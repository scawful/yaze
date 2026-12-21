from pathlib import Path


def session_card(state):
    path = Path(state.get("project_path") or "")
    if path.name == "project.yaze":
        path = path.parent
    return dict(
        project=path.stem or "Untitled",
        rom=Path(state.get("rom_path") or "").name or "No ROM",
        active=bool(state.get("active")),
        unsaved=bool(state.get("unsaved") or state.get("rom_dirty")),
    )


def project_card(command):
    result = command(8080, {"command": "status"}, timeout=4)
    if result.get("status") != "ok":
        raise ValueError()
    s = result["state"]
    panels = s.get("visible_panels") or []
    project = Path(str(s.get("project_path") or ""))
    if project.name == "project.yaze":
        project = project.parent
    build = ((s.get("workflow") or {}).get("build") or {}).get("state") or "idle"
    editor = next(
        (
            label
            for prefix, label in [
                ("overworld.", "Overworld"),
                ("dungeon.", "Dungeon"),
                ("graphics.", "Graphics"),
                ("palette.", "Palette"),
                ("message.", "Messages"),
            ]
            if any(p.startswith(prefix) for p in panels)
        ),
        "Workspace",
    )
    armed = False
    if editor == "Overworld":
        r = command(
            8080, {"command": "overworld.pencil", "pencil": {"op": "read"}}, timeout=4
        )
        armed = r.get("status") == "ok" and "viewport" in r.get("pencil", {})
    return dict(
        project=project.stem or "No project",
        rom=Path(str(s.get("rom_path") or "")).name or "No ROM",
        unsaved=bool(s.get("unsaved") or s.get("rom_dirty")),
        editor=editor,
        build=build,
        live=armed,
        sessions=[
            session_card(item) for item in s.get("sessions", []) if item.get("loaded")
        ],
        sessionCount=int(s.get("session_count", 0)),
    )
