"""Run python3 -B -m unittest test_yaze_gateway_health in scripts/dev."""
import hashlib
import os
from pathlib import Path
import subprocess
import tempfile
import unittest
from unittest import mock

import yaze_gateway_health as gateway


class GatewayHealthTest(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.home = Path(tmp.name)
        self.rom = self.home / "original.sfc"
        self.rom.write_bytes(b"saved")
        sha = hashlib.sha1(b"saved").hexdigest()
        self.project = self.home / "project.yaze"
        self.project.write_text(f"[rom]\nexpected_hash={sha}\n[files]\nrom_filename=original.sfc\n")
        self.health = dict(status="ok", service="z3ed", auth_required=True, stale=False,
                           build_channel="daily", git_sha="abc012345", rom_sha1=sha)
        self.info = self.home / "BUILD_INFO.txt"
        self.info.write_text("commit=abc012345" + "6" * 31 + "\n")

    def test_daily_must_match_the_deployment_and_saved_project(self):
        gateway.verify_health(self.health, self.project, self.home)
        for key, value in (("service", "yaze-editor-control/v1"), ("auth_required", False),
                           ("stale", True), ("stale", None), ("status", "busy"),
                           ("git_sha", "a"), ("git_sha", "fffffff"),
                           ("build_channel", "dev"), ("rom_sha1", "0" * 40)):
            with self.subTest(field=key, value=value), self.assertRaises(ValueError):
                gateway.verify_health(dict(self.health, **{key: value}), self.project, self.home)
        self.rom.write_bytes(b"next")
        with self.assertRaises(ValueError):
            gateway.verify_health(self.health, self.project, self.home)
        self.health["rom_sha1"] = hashlib.sha1(b"next").hexdigest()
        with self.assertRaises(ValueError):
            gateway.verify_health(self.health, self.project, self.home)

    def test_only_addresses_on_this_mac(self):
        with mock.patch.object(gateway, "command", side_effect=["", "10.0.0.8"]):
            self.assertEqual(gateway.local_address("0.0.0.0"), "10.0.0.8")
        with mock.patch.object(gateway, "command", return_value=""):
            self.assertEqual(gateway.local_address("0.0.0.0"), "127.0.0.1")
            with self.assertRaises(ValueError):
                gateway.local_address("192.0.2.1")

    @mock.patch.object(gateway.time, "sleep")
    def test_listener_and_unrelated_connection_cannot_pass(self, _sleep):
        sock = mock.Mock()
        sock.getsockname.return_value = ("10.0.0.2", 58442)
        sock.getpeername.return_value = ("10.0.0.2", 8080)
        other = "p321\nn*:8080\nn10.0.0.2:8080->10.0.0.2:58441\n"
        with mock.patch.object(gateway, "command", return_value=other):
            with self.assertRaises(ValueError):
                gateway.verify_peer(sock, "321")
        with mock.patch.object(gateway, "command", side_effect=[
                other, other + "n10.0.0.2:8080->10.0.0.2:58442\n"]) as cmd:
            gateway.verify_peer(sock, "321")
            self.assertIn("321", cmd.call_args.args)

    @mock.patch.object(gateway, "service_pid", side_effect=["51", "52"])
    @mock.patch.object(gateway, "verify_peer")
    @mock.patch.object(gateway.http.client, "HTTPConnection")
    def test_restart_invalidates_response(self, connection, peer, pid):
        response = connection.return_value.getresponse.return_value
        response.status = 200
        response.read.return_value = "{}"
        with self.assertRaisesRegex(ValueError, "restarted"):
            gateway.probe("service", "localhost", 8080, self.project)
        connection.return_value.close.assert_called_once()

    def test_mismatched_probe_cannot_bounce_an_identical_install(self):
        daily = self.home / ".local/yaze/daily/current"
        installed = self.home / ".yaze/gateway"
        tools = self.home / "bin"
        tools.mkdir()
        control = tools / "launchctl"
        control.write_text('#!/bin/sh\necho "$1" >> "$HOME/launches"\ntest "$1" = print\n')
        control.chmod(0o755)
        # Keep both service control and health entirely within this fixture.
        python = tools / "python3"
        python.write_text('#!/bin/sh\necho "health" >> "$HOME/launches"\nexit 1\n')
        python.chmod(0o755)
        for root in (daily, installed):
            (root / "assets").mkdir(parents=True)
            (root / "assets/test").write_text("kit")
            (root / "z3ed").write_bytes(b"binary")
            (root / "z3ed").chmod(0o755)
            digest = hashlib.sha256(b"binary").hexdigest()
            (root / "BUILD_INFO.txt").write_text(f"gateway_follow=daily\ncli_sha256={digest}\n")
        script = Path(__file__).with_name("yaze-gateway.sh")
        result = subprocess.run(["bash", str(script), "sync-daily"], capture_output=True,
                                env=dict(os.environ, HOME=str(self.home),
                                         PATH=str(tools) + os.pathsep + os.environ["PATH"]))
        self.assertNotEqual(result.returncode, 0)
        self.assertEqual((self.home / "launches").read_text().splitlines(), ["print", "health"])
        self.assertFalse((installed / "z3ed.prev").exists())


if __name__ == "__main__":
    unittest.main()
