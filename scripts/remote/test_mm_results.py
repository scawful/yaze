"""Evidence required for remote Yaze jobs. Tests run without SSH."""

import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
from mm_results import read_reports, receipt_root  # noqa: E402


SHA = "1234567890" * 4


class ReportsTest(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.root = Path(folder.name)
        self.summary = self.root / "summary.txt"
        self.primary = self.root / "junit.xml"
        self.cli = self.root / "junit-yaze_test_cli.xml"
        self.summary.write_text(
            f"sha={SHA}\nchecked_head={SHA}\nmode=filter\nexit=0\n"
            "targets=z3ed yaze_test_unit\nz3ed_commit=123456789\n"
            "reports=junit.xml,junit-yaze_test_cli.xml\n")
        self.primary.write_text('<testsuite tests="1"><testcase name="UI"/></testsuite>')
        self.cli.write_text(
            '<testsuites tests="2"><testsuite><testcase name="audit"/>'
            '<testcase name="fixture"><skipped/></testcase></testsuite></testsuites>')

    def check_reports(self):
        return read_reports(self.root, SHA, "filter")

    def proof(self, commit=SHA):
        return subprocess.run(
            [sys.executable, "-I", str(HERE / "mm_results.py"), "--proof",
             commit, str(self.root)], env=dict(os.environ, XDG_STATE_HOME=str(self.root)),
            text=True, capture_output=True, timeout=5)

    def test_cross_checkout_proof_requires_complete_transfer_and_all_binaries(self):
        with patch.dict(os.environ, XDG_STATE_HOME=str(self.root)):
            job = receipt_root(SHA) / "job"
        job.mkdir(parents=True)
        for src in [self.primary, self.cli, self.summary]:
            shutil.copyfile(src, job / src.name)
        self.assertEqual(self.proof().returncode, 1)
        (job / ".verified").write_text(SHA)
        self.assertIn("2 passed", self.proof().stdout)
        self.assertEqual(self.proof("a" * 40).returncode, 1)
        (job / self.cli.name).write_text('<testsuite><testcase><failure/></testcase></testsuite>')
        self.assertEqual(self.proof().returncode, 1)
        (job / self.cli.name).unlink()
        self.assertEqual(self.proof().returncode, 1)

    def test_nested_checkout_reports_reject_skips_only_and_build_only(self):
        job = self.root / "build" / "remote-mm" / "branch" / "job"
        job.mkdir(parents=True)
        for src in [self.primary, self.cli, self.summary]:
            shutil.copyfile(src, job / src.name)
        self.assertEqual(self.proof().returncode, 0)
        for case in job.glob("*.xml"):
            case.write_text('<testsuite><testcase><skipped/></testcase></testsuite>')
        self.assertEqual(self.proof().returncode, 1)
        (job / self.summary.name).write_text(
            f"sha={SHA}\nchecked_head={SHA}\nmode=build\nexit=0\nreports=\n")
        self.assertEqual(self.proof().returncode, 1)

    def test_old_flat_receipts_stay_local(self):
        folder = self.root / "build" / "remote-mm" / "branch"
        folder.mkdir(parents=True)
        (folder / "summary.txt").write_text(f"sha={SHA}\nmode=filter\nexit=0\n")
        shutil.copyfile(self.primary, folder / self.primary.name)
        self.assertEqual(self.proof().returncode, 0)
        with patch.dict(os.environ, XDG_STATE_HOME=str(self.root)):
            job = receipt_root(SHA) / "job"
        job.parent.mkdir(parents=True)
        folder.rename(job)
        (job / ".verified").write_text(SHA)
        self.assertEqual(self.proof().returncode, 1)

    def test_results_mode_is_local_even_on_a_miss(self):
        ssh = self.root / "ssh"
        ssh.write_text('#!/bin/sh\ntouch "$MM_TEST_CALLED"\nexit 44\n')
        ssh.chmod(0o700)
        marker = self.root / "called"
        env = dict(os.environ, XDG_STATE_HOME=str(self.root), MM_TEST_CALLED=str(marker),
                   PATH=f'{self.root}:{os.environ["PATH"]}')
        result = subprocess.run(
            ["bash", str(HERE / "mm-test.sh"), "HEAD", "--results"],
            cwd=HERE.parents[1], capture_output=True, text=True, timeout=5, env=env)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertFalse(marker.exists())
        self.assertFalse((self.root / "yaze").exists())

    def test_all_binaries_are_counted(self):
        self.assertEqual(self.check_reports(), (2, [], 1, "0"))

    def test_secondary_failure_is_never_hidden(self):
        self.cli.write_text('<testsuite><testcase name="audit"><failure/></testcase></testsuite>')
        self.assertEqual(self.check_reports()[1], ["audit (junit-yaze_test_cli.xml)"])

    def test_missing_or_extra_report_is_fatal(self):
        extra = self.root / "junit-other.xml"
        extra.write_text(self.primary.read_text())
        with self.assertRaises(ValueError):
            self.check_reports()
        extra.unlink()
        self.cli.unlink()
        with self.assertRaises(ValueError):
            self.check_reports()

    def test_wrong_checkout_or_old_binary_is_fatal(self):
        original = self.summary.read_text()
        for key in ("sha", "checked_head", "z3ed_commit"):
            with self.subTest(key=key):
                self.summary.write_text(original.replace(key + "=", key + "=bad"))
                with self.assertRaises(ValueError):
                    self.check_reports()

    def test_incomplete_xml_is_fatal(self):
        self.cli.write_text('<testsuite tests="2"><testcase/></testsuite>')
        with self.assertRaises(ValueError):
            self.check_reports()

    def test_build_only_has_no_fabricated_tests(self):
        self.primary.unlink()
        self.cli.unlink()
        self.summary.write_text(f"sha={SHA}\nchecked_head={SHA}\nmode=build\nexit=0\nreports=\n")
        self.assertEqual(read_reports(self.root, SHA, "build"), (0, [], 0, "0"))

    def test_objects_require_the_requested_files_and_real_outputs(self):
        self.primary.unlink()
        self.cli.unlink()
        self.summary.write_text(f"sha={SHA}\nchecked_head={SHA}\nmode=build\nexit=0\n"
                                "targets=selected-objects\nconfig=Debug\nreports=\n")
        files = ["src/demo.cc"]
        details = {"sha": SHA, "files": files, "config": "Debug", "objects": []}
        report = self.root / "objects.json"
        report.write_text(json.dumps(details))
        with self.assertRaisesRegex(ValueError, "empty object"):
            read_reports(self.root, SHA, "build", files)
        details["objects"] = ["src/sample.dir/Debug/demo.cc.obj"]
        report.write_text(json.dumps(details))
        with self.assertRaisesRegex(ValueError, "source"):
            read_reports(self.root, SHA, "build", ["src/other.cc"])
        self.assertEqual(read_reports(self.root, SHA, "build", files), (0, [], 0, "0"))

    def test_existing_output_refused_before_contacting_host(self):
        # Resolve the script while HEAD belongs to a real Yaze checkout.
        if not (HERE.parents[1] / ".git").exists():
            self.skipTest("needs a checkout")
        marker = self.root / "called"
        shim = self.root / "ssh"
        shim.write_text('#!/bin/sh\ntouch "$MM_TEST_CALLED"\nexit 44\n')
        shim.chmod(0o700)
        previous = self.summary.read_bytes()
        env = dict(os.environ, MM_HOST="fake", MM_TEST_CALLED=str(marker),
                   PATH=f'{self.root}:{os.environ["PATH"]}')
        result = subprocess.run(
            ["bash", str(HERE / "mm-test.sh"), "HEAD", "--out", str(self.root)],
            cwd=HERE.parents[1], capture_output=True, text=True, timeout=10, env=env)
        self.assertEqual(result.returncode, 3)
        self.assertIn("choose a new --out", result.stderr)
        self.assertEqual(previous, self.summary.read_bytes())
        self.assertFalse(marker.exists())


if __name__ == "__main__":
    unittest.main()
