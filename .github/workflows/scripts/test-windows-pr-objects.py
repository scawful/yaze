"""Exercise real CMake object names without a Yaze build or ROM."""

import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

SCRIPT = Path(__file__).resolve().with_name("windows-pr-objects.py")


class WindowsSelection(unittest.TestCase):
    def test_multi_config(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)

            def run(*args):
                return subprocess.check_output(args, cwd=root, text=True)

            def commit():
                run("git", "add", "src")
                run(
                    "git",
                    "-c",
                    "user.email=test@example.invalid",
                    "-c",
                    "user.name=Test",
                    "commit",
                    "-qm",
                    "fixture",
                )

            run("git", "init", "-q")
            src = root / "src"
            src.mkdir()
            (root / "CMakeLists.txt").write_text(
                "cmake_minimum_required(VERSION 3.22)\nproject(selection CXX)\n"
                "add_library(sample src/direct.cc src/changed.cc src/unrelated.cc)\n"
            )
            (src / "direct.cc").write_text('#include "used.h"\n')
            (src / "used.h").write_text("// old\n")
            (src / "changed.cc").write_text("// old\n")
            (src / "unrelated.cc").write_text("#error unrelated object compiled\n")
            commit()
            run(
                "cmake",
                "-S",
                ".",
                "-B",
                "build",
                "-G",
                "Ninja Multi-Config",
                "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON",
            )
            for name in ("used.h", "changed.cc", "note.txt"):
                (src / name).write_text("// new\n")
                commit()
                output = run(sys.executable, str(SCRIPT), "build", "RelWithDebInfo")
                self.assertIn(
                    "Selected 0 " if name == "note.txt" else "Selected 1 ", output
                )
            for name in ("direct.cc", "changed.cc"):
                self.assertTrue(
                    any((root / "build").glob(f"**/RelWithDebInfo/**/{name}.*"))
                )
            command = [sys.executable, str(SCRIPT), "build", "RelWithDebInfo",
                       "--receipt", "picked.json", "--only", "src/direct.cc"]
            run(*command, "src/used.h", "src/changed.cc")
            receipt = json.loads((root / "picked.json").read_text())
            self.assertEqual(len(receipt["objects"]), 2)
            self.assertEqual(receipt["sha"], run("git", "rev-parse", "HEAD").strip())
            (src / "other").mkdir()
            (src / "other" / "used.h").write_text("// no users\n")
            with self.assertRaises(subprocess.CalledProcessError):
                subprocess.run([*command, "src/other/used.h"], cwd=root,
                               capture_output=True, check=True)


if __name__ == "__main__":
    unittest.main()
