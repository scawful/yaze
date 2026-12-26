"""Exercise real CLI processes in a disposable shared event store."""

import json
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

BIN = Path(__file__).resolve().parents[1]
COORD = BIN / "coord"


class Ownership(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name).resolve()
        self.first = self.root / "yaze-worktrees" / "one"
        self.second = self.first.parent / "two"
        for path in (self.first, self.second):
            path.mkdir(parents=True)
        self.env = dict(
            os.environ, UNIVERSE_DIR=str(self.root), PROJECT_ROOT=str(self.first)
        )
        self.log = self.root / "events.jsonl"

    def cli(self, *args, code=0, cmd=COORD):
        result = subprocess.run(
            [cmd, *args], env=self.env, capture_output=True, text=True, timeout=15
        )
        self.assertEqual(result.returncode, code, (args, result.stderr))
        return result.stdout.strip()

    def tasks(self, *args):
        return json.loads(self.cli("task-list", "--format", "json", *args))

    def test_race_and_handoff(self):
        tid = self.cli("task-add", "--title", "writer")
        claim = ["task-claim", "--id", tid, "--agent"]
        children = [
            subprocess.Popen(
                [COORD, *claim, name], env=self.env, stderr=subprocess.PIPE
            )
            for name in ("A", "B")
        ]
        for child in children:
            child.communicate(timeout=15)
        codes = [child.returncode for child in children]
        self.assertEqual(sorted(codes), [0, 2])
        owner, other = ("A", "B") if codes[0] == 0 else ("B", "A")
        (task,) = self.tasks()
        self.assertEqual((task["assignee"], task["project_key"]), (owner, "yaze"))
        original = self.log.read_bytes()
        self.cli(*claim, owner)
        for action in ("task-heartbeat", "task-complete", "task-handoff"):
            extra = ["--to", "C"] if action == "task-handoff" else []
            self.cli(action, "--id", tid, "--agent", other, *extra, code=2)
        self.cli("--agent", other, cmd=BIN / "coord-heartbeat.sh", code=20)
        self.cli(*claim, owner, "--project-key", "other", code=2)
        self.cli(*claim, "C", code=2)
        self.cli("task-claim", "--id", "missing", "--agent", owner, code=2)
        self.assertEqual(original, self.log.read_bytes())
        self.env["PROJECT_ROOT"] = str(self.second)
        self.cli(
            "task-heartbeat",
            "--id",
            tid,
            "--agent",
            owner,
            "--if-version",
            task["version"],
        )
        self.assertEqual(len(self.tasks("--checkout", str(self.first))), 1)
        self.assertEqual(self.tasks("--checkout", str(self.second)), [])
        handoff = ["task-handoff", "--id", tid, "--agent", owner, "--to", other]
        self.cli(*handoff, "--if-version", task["version"], code=2)
        self.cli(*handoff)
        self.cli(*claim, owner, code=2)
        self.cli("task-heartbeat", "--id", tid, "--agent", owner, code=2)
        self.cli(*claim, other)
        self.assertEqual(len(self.tasks("--checkout", str(self.second))), 1)
        self.cli("task-complete", "--id", tid, "--agent", other)
        self.cli(*claim, other, code=2)
        self.cli("task-heartbeat", "--id", tid, "--agent", other, code=2)
        self.assertEqual(self.tasks()[0]["status"], "complete")

    def test_role_and_evidence_survive_pickup(self):
        tid = self.cli("task-add", "--title", "Persistence", "--role", "save")
        self.cli("task-claim", "--id", tid, "--agent", "A")
        self.cli(
            "task-handoff",
            "--id",
            tid,
            "--agent",
            "A",
            "--to",
            "B",
            "--note",
            "Preserve session",
            "--evidence",
            "Reopened input 12",
            "--next-action",
            "Match build receipt",
        )
        self.env["PROJECT_ROOT"] = str(self.second)
        self.cli("task-claim", "--id", tid, "--agent", "B")
        self.cli("task-heartbeat", "--id", tid, "--agent", "B", "--note", "Checking")
        self.cli(
            "task-heartbeat",
            "--id",
            tid,
            "--agent",
            "A",
            "--role",
            "other",
            "--evidence",
            "stale",
            code=2,
        )
        self.cli("rebuild-state")
        (task,) = self.tasks("--role", "save")
        self.assertEqual(self.tasks("--role", "other"), [])
        self.assertEqual(task["handoff_note"], "Preserve session")
        self.assertEqual(task["history"][2]["to"], "B")
        brief = self.cli("task-list", "--id", tid, "--format", "brief")
        for text in (
            "Owner: B",
            "Role: save",
            "Match build receipt",
            "Reopened input 12",
        ):
            self.assertIn(text, brief)
        self.cli(
            "task-complete",
            "--id",
            tid,
            "--agent",
            "B",
            "--evidence",
            "Receipt matched",
        )
        (done,) = self.tasks("--id", tid)
        self.assertNotIn("next_action", done)
        self.assertEqual(done["evidence"], "Receipt matched")
        self.assertEqual(done["history"][2]["evidence"], "Reopened input 12")

    def test_mixed_clients(self):
        key = str(self.first).lstrip("/").replace("/", ":")

        def legacy(kind, agent, project=key, tid="old"):
            with self.log.open("a") as log:
                print(
                    json.dumps(
                        dict(
                            type=kind,
                            agent=agent,
                            task_id=tid,
                            project_key=project,
                            title=tid,
                        )
                    ),
                    file=log,
                )

        legacy("task_added", "A", "hobby:yaze")
        legacy("task_claimed", "A")
        legacy("task_heartbeat", "B")  # Existing last owner at cutover.
        legacy("task_added", "X", "other", "unrelated")
        legacy("task_added", "C", "src:yaze:.claude:worktrees:branch", "claude")
        self.assertEqual({t["task_id"] for t in self.tasks()}, {"old", "claude"})
        original = self.log.read_bytes()
        self.assertEqual(self.tasks("--status", "active")[0]["assignee"], "B")
        self.cli("task-heartbeat", "--id", "old", "--agent", "B")
        legacy("task_heartbeat", "A", "yaze")
        legacy("task_claimed", "A")
        legacy("task_completed", "A")
        legacy("task_heartbeat", "B", "yaze")
        self.cli("rebuild-state")
        (task,) = self.tasks("--project-key", "hobby:yaze", "--status", "active")
        self.assertEqual(
            (task["task_id"], task["assignee"], task["status"]), ("old", "B", "active")
        )
        self.assertEqual(len(task["history"]), 5)
        self.assertEqual(task["checkout"], key)
        self.assertIn("`old`", self.cli("task-generate-board"))
        self.assertNotIn("unrelated", self.cli("task-generate-board"))
        self.assertEqual(self.tasks("--project-key", "other")[0]["assignee"], "X")
        self.assertTrue(self.log.read_bytes().startswith(original))
        self.assertEqual(
            json.loads((self.root / "state.json").read_text())["tasks"]["old"][
                "project_key"
            ],
            key,
        )


if __name__ == "__main__":
    unittest.main()
