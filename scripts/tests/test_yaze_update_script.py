"""Runs scripts/dev/test-yaze-update.sh (Oracle launcher relaunch, no silent
repin, channel-owned z3ed) so the shell contract is part of scripts/tests."""

from __future__ import annotations

import subprocess
import unittest
from pathlib import Path

UPDATE_TEST = Path(__file__).resolve().parents[1] / "dev" / "test-yaze-update.sh"


class YazeUpdateScriptTest(unittest.TestCase):
    def test_shell_contract(self):
        result = subprocess.run(
            ["/bin/bash", str(UPDATE_TEST)], text=True, capture_output=True, check=False
        )
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("no-silent-repin", result.stdout)


if __name__ == "__main__":
    unittest.main()
