from project_card import project_card
import json


def test_project():
    calls = []

    def command(port, body, timeout):
        calls.append(body)
        if body["command"] == "status":
            state = dict(
                project_path="/private/world.yazeproj/project.yaze",
                rom_path="/private/main.sfc",
                visible_panels=["overworld.canvas"],
                session_count=2,
                rom_dirty=True,
            )
            state["sessions"] = [
                dict(state, active=True, loaded=True),
                dict(project_path="/private/second.yaze", rom_path="", loaded=True),
            ]
            return dict(status="ok", state=state)
        assert body == {"command": "overworld.pencil", "pencil": {"op": "read"}}
        return dict(status="error")

    result = project_card(command)
    assert (
        result["project"] == "world"
        and result["rom"] == "main.sfc"
        and result["unsaved"]
    )
    assert (
        not result["live"]
        and result["sessions"][0]["active"]
        and not result["sessions"][1]["active"]
    )
    assert "/private/" not in json.dumps(result)
    assert len(calls) == 2


if __name__ == "__main__":
    test_project()
    print("OK project and sessions, path privacy, read-only with Live Pencil off")
