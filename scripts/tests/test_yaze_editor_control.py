import importlib.util
import io
import json
from pathlib import Path
import tempfile
import unittest
from unittest.mock import Mock, patch
import urllib.error

spec = importlib.util.spec_from_file_location(
    "yaze_editor_control", Path(__file__).parents[1] / "yaze_editor_control.py")
control = importlib.util.module_from_spec(spec)
spec.loader.exec_module(control)


class EditorControlClientTest(unittest.TestCase):
    def swap_receipt(self):
        return {"protocol": control.PROTOCOL, "status": "ok", "state": {
            "pid": 42, "session_id": 7, "project_path": "/private/main.yaze",
            "rom_path": "/private/current.sfc", "rom_sha256": "a" * 64}}

    def test_swap_uses_retained_identity_and_does_not_retry_rejection(self):
        receipt = self.swap_receipt()
        observed = {**receipt, "capabilities": {"commands": ["project.rom.swap"]},
                    "state": {**receipt["state"], "pid": 99}}
        rejected = {**observed, "status": "error", "http_status": 409}
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "expected.json"
            path.write_text(json.dumps(receipt))
            argv = ["control", "project-rom-swap", "/private/next.sfc",
                    "--sha256", "b" * 64, "--expected-state", str(path)]
            with patch.object(control.sys, "argv", argv), \
                 patch.object(control, "connect", return_value=observed), \
                 patch.object(control, "command", return_value=rejected) as command, \
                 patch.object(control.sys, "stdout", io.StringIO()):
                self.assertEqual(control.main(), 1)
            command.assert_called_once()
            body = command.call_args.args[1]
            self.assertEqual(body["command"], "project.rom.swap")
            self.assertEqual(body["expected"], receipt["state"])
            self.assertEqual(body["candidate_sha256"], "b" * 64)

    def test_swap_rejects_malformed_receipt_before_connecting(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "expected.json"
            for field, invalid in (("pid", True), ("session_id", 1.5),
                                   ("rom_path", "relative.sfc"),
                                   ("rom_sha256", "A" * 64)):
                with self.subTest(field=field):
                    receipt = self.swap_receipt()
                    receipt["state"][field] = invalid
                    path.write_text(json.dumps(receipt))
                    argv = ["control", "project-rom-swap", "/private/next.sfc",
                            "--sha256", "b" * 64, "--expected-state", str(path)]
                    with patch.object(control.sys, "argv", argv), \
                         patch.object(control, "connect") as connect, \
                         patch.object(control.sys, "stderr", io.StringIO()):
                        self.assertEqual(control.main(), 1)
                    connect.assert_not_called()

    def test_swap_refuses_editor_without_capability(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "expected.json"
            path.write_text(json.dumps(self.swap_receipt()))
            argv = ["control", "project-rom-swap", "/private/next.sfc",
                    "--sha256", "b" * 64, "--expected-state", str(path)]
            with patch.object(control.sys, "argv", argv), \
                 patch.object(control, "connect", return_value=self.swap_receipt()), \
                 patch.object(control, "command") as command, \
                 patch.object(control.sys, "stderr", io.StringIO()):
                self.assertEqual(control.main(), 1)
            command.assert_not_called()

    def test_sends_explicit_local_header_and_preserves_completed_identity(self):
        body = {"protocol": control.PROTOCOL, "status": "ok",
                "state": {"project_path": "/test.yaze", "pid": 42}}
        opener = Mock()
        opener.open.return_value = io.BytesIO(json.dumps(body).encode())
        with patch.object(control.urllib.request, "build_opener", return_value=opener):
            self.assertEqual(control.command(8080, {"command": "status"}), body)
        request = opener.open.call_args.args[0]
        self.assertEqual(request.full_url, "http://127.0.0.1:8080/api/v1/editor/control")
        self.assertEqual(request.get_header("X-yaze-control"), "1")

    def test_workspace_view_reuses_saved_identity_and_defaults_to_no_focus(self):
        saved = self.swap_receipt()
        observed = {**saved,
                    "capabilities": {"commands": ["workspace.view.open"]},
                    "state": {**saved["state"], "pid": 99}}
        rejected = {**observed, "status": "error", "http_status": 409}
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "expected.json"
            path.write_text(json.dumps(saved))
            argv = ["control", "workspace-view-open", "room", "0xe8",
                    "--placement", "detached", "--expected-state", str(path)]
            with patch.object(control.sys, "argv", argv), \
                 patch.object(control, "connect", return_value=observed), \
                 patch.object(control, "command", return_value=rejected) as command, \
                 patch.object(control.sys, "stdout", io.StringIO()):
                self.assertEqual(control.main(), 1)
            command.assert_called_once_with(8080, {
                "command": "workspace.view.open", "kind": "room", "id": 0xE8,
                "placement": "detached", "focus": False, "expected": saved["state"],
            })

    def test_preserves_cancelled_timeout_error(self):
        body = {"protocol": control.PROTOCOL, "status": "error",
                "error": "cancelled without execution"}
        error = urllib.error.HTTPError("http://127.0.0.1", 504, "timeout", {},
                                       io.BytesIO(json.dumps(body).encode()))
        opener = Mock()
        opener.open.side_effect = error
        with patch.object(control.urllib.request, "build_opener", return_value=opener):
            self.assertEqual(control.command(8080, {"command": "status"}), body)

    def test_does_not_launch_duplicate_running_editor(self):
        with patch.object(control, "command", side_effect=urllib.error.URLError("offline")), \
             patch.object(control.subprocess, "run", return_value=Mock(returncode=0)), \
             patch.object(control.subprocess, "Popen") as launch:
            with self.assertRaisesRegex(RuntimeError, "already running"):
                control.connect(8080, True, Path("/Applications/yaze.app/Contents/MacOS/yaze"))
            launch.assert_not_called()

    def offer_status(self, commands=("overworld.cells.read", "proposal.offer")):
        return {**self.swap_receipt(), "capabilities": {"commands": list(commands)}}

    def write_draft(self, directory, **overrides):
        draft = {"id": "ridge-a", "title": "Ridge A", "author": "agent",
                 "why": "test", "map_id": 0x28,
                 "cells": [{"x": 1, "y": 2, "proposed": 0x10},
                           {"x": 3, "y": 4, "proposed": 0x20}], **overrides}
        path = Path(directory) / "draft.json"
        path.write_text(json.dumps(draft))
        return path

    def test_offer_uses_one_read_for_expected_tiles_and_identity(self):
        state = self.swap_receipt()["state"]
        read = {"protocol": control.PROTOCOL, "status": "ok", "map_id": 0x28,
                "state": state,
                "cells": [{"x": 1, "y": 2, "tile16": 0x05},
                          {"x": 3, "y": 4, "tile16": 0x20}]}
        offered = {"protocol": control.PROTOCOL, "status": "ok", "ready": 1}
        with tempfile.TemporaryDirectory() as directory:
            draft = self.write_draft(directory)
            out = Path(directory) / "proposals"
            argv = ["control", "proposal-offer", str(draft), "--out-dir", str(out)]
            with patch.object(control.sys, "argv", argv), \
                 patch.object(control, "connect", return_value=self.offer_status()), \
                 patch.object(control, "command", side_effect=[read, offered]) as command, \
                 patch.object(control.sys, "stdout", io.StringIO()) as stdout:
                self.assertEqual(control.main(), 0)
            reader, offer = (call.args[1] for call in command.call_args_list)
            self.assertEqual(reader, {"command": "overworld.cells.read", "map_id": 0x28,
                                      "cells": [{"x": 1, "y": 2}, {"x": 3, "y": 4}]})
            packet_path = out / "ridge-a" / "proposal.json"
            data = packet_path.read_bytes()
            packet = json.loads(data)
            self.assertEqual(packet["schema"], control.PROPOSAL_SCHEMA)
            # (3,4) already holds its proposed tile, so it is left out.
            self.assertEqual(packet["cells"],
                             [{"x": 1, "y": 2, "expected": 0x05, "proposed": 0x10}])
            self.assertEqual(offer["path"], str(packet_path.resolve()))
            self.assertEqual(offer["proposal_sha256"],
                             control.hashlib.sha256(data).hexdigest())
            self.assertEqual(offer["expected"], state)
            result = json.loads(stdout.getvalue())
            self.assertEqual(result["unchanged_cells"], [{"x": 3, "y": 4}])

    def test_reoffer_preserves_authored_and_captured_original_tiles(self):
        cells = [{"x": 1, "y": 2, "expected": 5, "proposed": 10},
                 {"x": 3, "y": 4, "proposed": 12},
                 {"x": 5, "y": 6, "proposed": 14}]
        with tempfile.TemporaryDirectory() as directory:
            draft = self.write_draft(directory, cells=cells)
            out = Path(directory) / "offers"
            def offer(tiles):
                read = {"status": "ok", "map_id": 0x28, "state": self.swap_receipt()["state"],
                        "cells": [{"x": c["x"], "y": c["y"], "tile16": tile}
                                  for c, tile in zip(cells, tiles)]}
                with patch.object(control, "command", side_effect=[read, {"status": "ok"}]):
                    result = control.offer_proposal(8080, control.proposal_draft(draft), out)
                return json.loads(Path(result["packet_path"]).read_text())["cells"]

            first = offer([9, 6, 14])
            self.assertEqual([c["expected"] for c in first], [5, 6])
            # The author omits a known guard, the user applies the second tile,
            # and the agent now proposes a change to the former no-op.
            del cells[0]["expected"]
            cells[2]["proposed"] = 15
            self.write_draft(directory, cells=cells)
            revised = offer([9, 12, 20])
            self.assertEqual([c["expected"] for c in revised], [5, 6, 14])
            self.assertEqual([c["proposed"] for c in revised], [10, 12, 15])
            withdrawn = cells.pop(0)
            self.write_draft(directory, cells=cells)
            self.assertEqual(len(offer([12, 20])), 2)
            cells.insert(0, withdrawn)
            self.write_draft(directory, cells=cells)
            self.assertEqual(offer([9, 12, 20]), revised)
            cells[0]["expected"] = 9
            self.write_draft(directory, cells=cells)
            with self.assertRaisesRegex(ValueError, "changes the original"):
                offer([9, 12, 20])
            self.assertEqual(json.loads((out / "ridge-a/proposal.json").read_text())["cells"],
                             revised)

    def test_offer_refuses_bad_draft_before_contacting_editor(self):
        bad_drafts = [{"cells": [{"x": 0, "y": 0, "expected": True, "proposed": 1}]},
                      {"id": ".."}, {"id": "a/b"}, {"title": ""},
                      {"cells": [{"x": 32, "y": 0, "proposed": 1}]},
                      {"cells": [{"x": 0, "y": 0, "proposed": 1},
                                 {"x": 0, "y": 0, "proposed": 2}]}]
        for override in bad_drafts:
            with tempfile.TemporaryDirectory() as directory:
                draft = self.write_draft(directory, **override)
                argv = ["control", "proposal-offer", str(draft),
                        "--out-dir", str(Path(directory) / "out")]
                with patch.object(control.sys, "argv", argv), \
                     patch.object(control, "connect") as connect, \
                     patch.object(control, "command") as command, \
                     patch.object(control.sys, "stderr", io.StringIO()):
                    self.assertEqual(control.main(), 1, override)
                connect.assert_not_called()
                command.assert_not_called()

    def test_board_write_copies_media_offline_and_keeps_feedback(self):
        png = control.PNG_SIGNATURE + b"board image"
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root / "shot.png").write_bytes(png)
            (root / "clip.mp4").write_bytes(b"video")
            draft = {"id": "q195-001", "title": "Docks boat", "author": "codex",
                     "status": "current", "order": 3,
                     "subject": {"kind": "map", "id": "$4B", "label": "Docks"},
                     "media": [{"path": "shot.png", "caption": "Before"},
                               {"path": "clip.mp4", "kind": "video"}]}
            (root / "draft.json").write_text(json.dumps(draft))
            boards = root / "boards"
            argv = ["control", "board-write", str(root / "draft.json"),
                    "--boards-dir", str(boards)]
            with patch.object(control.sys, "argv", argv), \
                 patch.object(control, "connect") as connect, \
                 patch.object(control.sys, "stdout", io.StringIO()):
                self.assertEqual(control.main(), 0)
            connect.assert_not_called()
            board = json.loads((boards / "q195-001" / "board.json").read_text())
            self.assertEqual(board["schema"], "yaze.review_board.v1")
            self.assertEqual(board["order"], 3)
            self.assertEqual(board["media"][0]["path"], "media/1-shot.png")
            self.assertEqual(board["media"][1]["path"], "media/2-clip.mp4")
            self.assertEqual(board["media"][1]["kind"], "video")
            self.assertEqual((boards / "q195-001" / board["media"][0]["path"]).read_bytes(), png)
            feedback = boards / "q195-001" / "feedback-q195-001.json"
            feedback.write_text("{}")
            with patch.object(control.sys, "argv", argv), \
                 patch.object(control.sys, "stdout", io.StringIO()):
                self.assertEqual(control.main(), 0)
            self.assertEqual(feedback.read_text(), "{}")

    def test_board_write_refuses_bad_media_and_hash_mismatch(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root / "shot.png").write_bytes(control.PNG_SIGNATURE + b"x")
            (root / "fake.png").write_bytes(b"not a png")
            def draft(**media):
                path = root / "draft.json"
                path.write_text(json.dumps({"id": "b1", "title": "T", "media": [media]}))
                return path
            with self.assertRaises(ValueError):
                control.board_draft(draft(path="fake.png"))
            with self.assertRaises(ValueError):
                control.board_draft(draft(path="shot.png", kind="audio"))
            with self.assertRaises(ValueError):
                control.board_draft(draft(path="missing.png"))
            bad = control.board_draft(draft(path="shot.png", sha256="0" * 64))
            with self.assertRaises(ValueError):
                control.write_board(bad, root / "boards")
            path = root / "draft.json"
            path.write_text(json.dumps({"id": "..", "title": "T",
                                        "media": [{"path": "shot.png"}]}))
            with self.assertRaises(ValueError):
                control.board_draft(path)

    def test_default_boards_dir_follows_app_data_override(self):
        with patch.dict(control.os.environ, {"YAZE_APP_DATA_DIR": "/private/appdata"}):
            self.assertEqual(control.default_boards_dir(),
                             Path("/private/appdata/review_boards"))


    def test_offer_copies_png_attachments_with_their_hash(self):
        state = self.swap_receipt()["state"]
        read = {"protocol": control.PROTOCOL, "status": "ok", "map_id": 0x28,
                "state": state,
                "cells": [{"x": 1, "y": 2, "tile16": 0x05},
                          {"x": 3, "y": 4, "tile16": 0x05}]}
        offered = {"protocol": control.PROTOCOL, "status": "ok", "attachments": 1}
        png = control.PNG_SIGNATURE + b"rest of image"
        with tempfile.TemporaryDirectory() as directory:
            (Path(directory) / "Before After.png").write_bytes(png)
            draft = self.write_draft(directory, attachments=[
                {"path": "Before After.png", "caption": "Ridge before/after"}])
            out = Path(directory) / "proposals"
            argv = ["control", "proposal-offer", str(draft), "--out-dir", str(out)]
            with patch.object(control.sys, "argv", argv), \
                 patch.object(control, "connect", return_value=self.offer_status()), \
                 patch.object(control, "command", side_effect=[read, offered]), \
                 patch.object(control.sys, "stdout", io.StringIO()):
                self.assertEqual(control.main(), 0)
            folder = out / "ridge-a"
            packet = json.loads((folder / "proposal.json").read_text())
            self.assertEqual(packet["attachments"], [
                {"path": "attachments/1-Before_After.png",
                 "sha256": control.hashlib.sha256(png).hexdigest(),
                 "caption": "Ridge before/after"}])
            self.assertEqual((folder / "attachments/1-Before_After.png").read_bytes(), png)

    def test_offer_refuses_to_write_through_symlinks(self):
        state = self.swap_receipt()["state"]
        read = {"protocol": control.PROTOCOL, "status": "ok", "map_id": 0x28,
                "state": state,
                "cells": [{"x": 1, "y": 2, "tile16": 0x05},
                          {"x": 3, "y": 4, "tile16": 0x05}]}
        png = control.PNG_SIGNATURE + b"x"
        layouts = ["attachments", "file", "folder", "packet"]
        for layout in layouts:
            with tempfile.TemporaryDirectory() as directory, \
                 tempfile.TemporaryDirectory() as elsewhere:
                (Path(directory) / "a.png").write_bytes(png)
                victim = Path(elsewhere) / "victim"
                victim.write_bytes(b"keep")
                draft = self.write_draft(directory, attachments=[{"path": "a.png"}])
                out = Path(directory) / "out"
                folder = out / "ridge-a"
                if layout == "folder":
                    out.mkdir()
                    folder.symlink_to(elsewhere, target_is_directory=True)
                else:
                    (folder / "attachments").mkdir(parents=True)
                if layout == "attachments":
                    (folder / "attachments").rmdir()
                    (folder / "attachments").symlink_to(elsewhere,
                                                        target_is_directory=True)
                elif layout == "file":
                    (folder / "attachments/1-a.png").symlink_to(victim)
                elif layout == "packet":
                    (folder / "proposal.json").symlink_to(victim)
                argv = ["control", "proposal-offer", str(draft), "--out-dir", str(out)]
                with patch.object(control.sys, "argv", argv), \
                     patch.object(control, "connect", return_value=self.offer_status()), \
                     patch.object(control, "command", side_effect=[read]) as command, \
                     patch.object(control.sys, "stderr", io.StringIO()), \
                     patch.object(control.sys, "stdout", io.StringIO()):
                    self.assertEqual(control.main(), 1, layout)
                self.assertEqual(command.call_count, 1, layout)  # read only, no offer
                self.assertEqual(victim.read_bytes(), b"keep", layout)
                self.assertEqual(sorted(p.name for p in Path(elsewhere).iterdir()),
                                 ["victim"], layout)

    def test_offer_refuses_bad_attachments_before_contacting_editor(self):
        png = control.PNG_SIGNATURE + b"x"
        bad = [[{"path": "a.png"}] * 5, [{"path": "a.jpg"}], [{"path": "text.png"}],
               [{"path": "missing.png"}], [{"path": "a.png", "caption": "c" * 201}],
               [{"caption": "no path"}], {"path": "a.png"}]
        for attachments in bad:
            with tempfile.TemporaryDirectory() as directory:
                (Path(directory) / "a.png").write_bytes(png)
                (Path(directory) / "a.jpg").write_bytes(png)
                (Path(directory) / "text.png").write_bytes(b"not a png")
                draft = self.write_draft(directory, attachments=attachments)
                argv = ["control", "proposal-offer", str(draft),
                        "--out-dir", str(Path(directory) / "out")]
                with patch.object(control.sys, "argv", argv), \
                     patch.object(control, "connect") as connect, \
                     patch.object(control.sys, "stderr", io.StringIO()):
                    self.assertEqual(control.main(), 1, attachments)
                connect.assert_not_called()
                self.assertFalse((Path(directory) / "out").exists())

    def test_offer_writes_nothing_when_read_fails_or_editor_lacks_support(self):
        failed = {"protocol": control.PROTOCOL, "status": "error",
                  "error": "Map must be a ROM overworld map"}
        for status, reads in ((self.offer_status(), [failed]),
                              (self.offer_status(("proposal.offer",)), [])):
            with tempfile.TemporaryDirectory() as directory:
                draft = self.write_draft(directory)
                out = Path(directory) / "out"
                argv = ["control", "proposal-offer", str(draft), "--out-dir", str(out)]
                with patch.object(control.sys, "argv", argv), \
                     patch.object(control, "connect", return_value=status), \
                     patch.object(control, "command", side_effect=reads) as command, \
                     patch.object(control.sys, "stderr", io.StringIO()):
                    self.assertEqual(control.main(), 1)
                self.assertEqual(command.call_count, len(reads))
                self.assertFalse(out.exists())

    def test_v2_draft_keeps_actor_moves_and_requires(self):
        draft = {"id": "dream", "title": "Dream", "groups": [{"id": "inflow"}],
                 "cells": [{"map_id": 88, "group": "inflow", "x": 1, "y": 2,
                            "expected": 5, "proposed": 6}],
                 "notes": [{"group": "inflow", "map_id": 88, "type": "actor",
                            "points": [[10, 20], [40, 20]]}],
                 "requires": [{"kind": "tile16_define", "ids": ["0xF2B", 3932],
                               "defs": "defs.json", "note": "dropped"}]}
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "draft.json"
            path.write_text(json.dumps(draft))
            parsed = control.proposal_draft(path)
            read = {"status": "ok", "map_id": 88,
                    "cells": [{"x": 1, "y": 2, "tile16": 5}],
                    "state": self.swap_receipt()["state"]}
            packet, _, _ = control.proposal_packet(parsed, [read])
            self.assertEqual(packet["notes"][0]["points"], [[10, 20], [40, 20]])
            self.assertEqual(packet["requires"], [{"kind": "tile16_define",
                                                   "ids": ["0xF2B", 3932],
                                                   "defs": "defs.json"}])
            for bad in ([{"kind": "sprite", "ids": [1]}],
                        [{"kind": "tile16_define", "ids": ["F2B"]}]):
                path.write_text(json.dumps(dict(draft, requires=bad)))
                with self.assertRaises(ValueError):
                    control.proposal_draft(path)

    def test_rejects_unrelated_service(self):
        opener = Mock()
        opener.open.return_value = io.BytesIO(b'{"status":"ok"}')
        with patch.object(control.urllib.request, "build_opener", return_value=opener):
            with self.assertRaisesRegex(RuntimeError, "not the guarded Yaze"):
                control.command(8080, {"command": "status"})

    def test_new_navigation_and_preview_cli_commands(self):
        cases = [
            (["control", "editor-switch", "oracle"],
             {"command": "editor.switch", "editor": "Oracle"}),
            (["control", "panel-open", "agent.review_boards", "--focus"],
             {"command": "panel.open", "panel": "agent.review_boards", "focus": True}),
            (["control", "overworld-select", "0x2A", "--tile-x", "12", "--tile-y", "18"],
             {"command": "overworld.select", "map_id": 0x2A, "tile_x": 12, "tile_y": 18}),
            (["control", "graphics-select", "--sheet-id", "0xE0"],
             {"command": "graphics.select", "sheet_id": 224}),
            (["control", "graphics-select", "--asset-id", "wall_stone", "--page", "1"],
             {"command": "graphics.select", "asset_id": "wall_stone", "page": 1}),
            (["control", "sprite-select", "0x3B", "--actor"],
             {"command": "sprite.select", "actor_id": 0x3B}),
            (["control", "wall-kit-preview", "0x12", "--kit-id", "stone_kit", "--profile-id", "2"],
             {"command": "wall_kit.preview", "room_id": 0x12, "kit_id": "stone_kit", "profile_id": 2}),
            (["control", "wall-kit-preview", "5", "--clear"],
             {"command": "wall_kit.preview", "room_id": 5, "clear": True}),
            (["control", "review-list"],
             {"command": "review.list"}),
            (["control", "review-dismiss", "card-1"],
             {"command": "review.dismiss", "id": "card-1"}),
        ]
        all_cmds = [
            "editor.switch", "panel.open", "overworld.select", "graphics.select",
            "sprite.select", "wall_kit.preview", "review.publish", "review.list",
            "review.dismiss",
        ]
        ok_status = {
            "protocol": control.PROTOCOL,
            "status": "ok",
            "capabilities": {"commands": all_cmds},
        }
        for argv, expected_payload in cases:
            with patch.object(control.sys, "argv", argv), \
                 patch.object(control, "connect", return_value=ok_status), \
                 patch.object(control, "command", return_value={"status": "ok"}) as cmd, \
                 patch.object(control.sys, "stdout", io.StringIO()):
                self.assertEqual(control.main(), 0, argv)
            cmd.assert_called_once_with(8080, expected_payload)

    def test_review_publish_cli_inline_and_validation(self):
        ok_status = {
            "protocol": control.PROTOCOL,
            "status": "ok",
            "capabilities": {"commands": ["review.publish"]},
        }
        argv = [
            "control", "review-publish",
            "--title", "Dungeon Wall Kit Pass",
            "--agent", "claude",
            "--summary", "Auditioned stone kit on Room 0x12",
            "--room-id", "0x12",
            "--kit-id", "stone_alt",
            "--map-id", "4",
            "--tile-x", "10",
            "--tile-y", "12",
            "--screenshot", "shot1.png",
            "--action", '{"label":"Inspect","command":"panel.open","panel":"agent.review_boards"}',
            "--no-open",
        ]
        with patch.object(control.sys, "argv", argv), \
             patch.object(control, "connect", return_value=ok_status), \
             patch.object(control, "command", return_value={"status": "ok"}) as cmd, \
             patch.object(control.sys, "stdout", io.StringIO()):
            self.assertEqual(control.main(), 0)
        sent = cmd.call_args[0][1]
        self.assertEqual(sent["command"], "review.publish")
        self.assertEqual(sent["room_id"], 0x12)
        self.assertEqual(sent["kit_id"], "stone_alt")
        self.assertEqual(sent["map_id"], 4)
        self.assertEqual(sent["tile_x"], 10)
        self.assertEqual(sent["tile_y"], 12)
        self.assertEqual(sent["screenshot_paths"], ["shot1.png"])
        self.assertEqual(sent["open_showcase"], False)

    def test_new_cli_validation_rejects_bad_arguments(self):
        bad_argvs = [
            ["control", "editor-switch", "UnknownEd"],
            ["control", "panel-open", "   "],
            ["control", "overworld-select", "0xC0"],
            ["control", "overworld-select", "5", "--tile-x", "1"],
            ["control", "graphics-select"],
            ["control", "graphics-select", "--sheet-id", "1", "--asset-id", "foo"],
            ["control", "graphics-select", "--sheet-id", "255"],
            ["control", "sprite-select", "256"],
            ["control", "wall-kit-preview", "10"],
            ["control", "review-publish", "--summary", "missing title"],
            ["control", "review-dismiss", "   "],
        ]
        for argv in bad_argvs:
            with patch.object(control.sys, "argv", argv), \
                 patch.object(control, "connect") as conn, \
                 patch.object(control.sys, "stderr", io.StringIO()):
                self.assertEqual(control.main(), 1, argv)
            conn.assert_not_called()

    def test_new_commands_fail_gracefully_if_capability_missing(self):
        old_status = {
            "protocol": control.PROTOCOL,
            "status": "ok",
            "capabilities": {"commands": ["status"]},
        }
        with patch.object(control.sys, "argv", ["control", "review-list"]), \
             patch.object(control, "connect", return_value=old_status), \
             patch.object(control, "command") as cmd, \
             patch.object(control.sys, "stderr", io.StringIO()):
            self.assertEqual(control.main(), 1)
        cmd.assert_not_called()


if __name__ == "__main__":
    unittest.main()
