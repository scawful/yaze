"""Contract tests for local release channels (dev/daily/release).

Covers scripts/install-nightly-local.sh channel config, RelWithDebInfo
enforcement, CHANGES.txt generation and scripts/promote-channel-local.sh.
Everything runs against temporary directories; no build or host state is used.

Run: python3 -m unittest discover -s scripts/tests -v
"""

from __future__ import annotations

import hashlib
import json
import os
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

SCRIPTS_DIR = Path(__file__).resolve().parents[1]
INSTALLER = SCRIPTS_DIR / "install-nightly-local.sh"
PROMOTER = SCRIPTS_DIR / "promote-channel-local.sh"

FAKE_BINARY = """#!/bin/bash
here="$(dirname "$0")"
info=""
for candidate in "$here/BUILD_INFO.txt" "$here/../../../BUILD_INFO.txt"; do
  [[ -f "$candidate" ]] && info="$candidate" && break
done
channel=dev
if [[ -n "$info" ]]; then
  value="$(sed -n 's/^channel=//p' "$info" | head -n 1)"
  [[ -z "$value" ]] || channel="$value"
fi
channel="${YAZE_BUILD_CHANNEL:-$channel}"
echo "0.8.0+gfixture · $channel · 2026-01-01T00:00:00Z"
"""


def run(args, env=None, cwd=None):
    merged = dict(os.environ)
    for key in list(merged):
        if key.startswith("YAZE_"):
            del merged[key]
    merged.update(env or {})
    return subprocess.run(
        args, env=merged, cwd=cwd, text=True, capture_output=True, check=False
    )


def git(repo, *args):
    return subprocess.run(
        ["git", "-C", str(repo), "-c", "user.name=Test", "-c", "user.email=t@example.invalid",
         "-c", "commit.gpgsign=false", *args],
        text=True, capture_output=True, check=True,
    ).stdout.strip()


def make_repo(root: Path, count: int):
    repo = root / "repo"
    repo.mkdir()
    git(repo, "init", "-q")
    commits = []
    for index in range(count):
        (repo / "file.txt").write_text(f"{index}\n")
        git(repo, "add", "file.txt")
        git(repo, "commit", "-q", "-m", f"change {index}")
        commits.append(git(repo, "rev-parse", "HEAD"))
    return repo, commits


class ChannelConfigTest(unittest.TestCase):
    def config(self, **env):
        with tempfile.TemporaryDirectory() as home:
            result = run([str(INSTALLER), "--print-config"], {"HOME": home, **env})
        values = dict(
            line.split("=", 1) for line in result.stdout.splitlines() if "=" in line
        )
        return result, values, home

    def test_default_channel_is_dev(self):
        result, values, home = self.config()
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(values["channel"], "dev")
        self.assertEqual(values["prefix"], f"{home}/.local/yaze/dev")
        self.assertTrue(values["app_link"].endswith("/Applications/Yaze Dev.app"))

    def test_daily_channel_derives_paths(self):
        result, values, home = self.config(YAZE_CHANNEL="daily")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(values["prefix"], f"{home}/.local/yaze/daily")
        self.assertEqual(values["build_type"], "RelWithDebInfo")
        self.assertTrue(values["app_link"].endswith("/Applications/Yaze Daily.app"))

    def test_channel_derived_from_prefix_basename(self):
        _, values, _ = self.config(YAZE_NIGHTLY_PREFIX="/tmp/somewhere/daily")
        self.assertEqual(values["channel"], "daily")
        _, values, _ = self.config(YAZE_NIGHTLY_PREFIX="/tmp/somewhere/custom")
        self.assertEqual(values["channel"], "dev")

    def test_unknown_channel_is_rejected(self):
        result, _, _ = self.config(YAZE_CHANNEL="nightly")
        self.assertEqual(result.returncode, 2)
        self.assertIn("Unknown YAZE_CHANNEL", result.stderr)

    def test_daily_and_release_refuse_debug_builds(self):
        for channel in ("daily", "release"):
            result, _, _ = self.config(
                YAZE_CHANNEL=channel, YAZE_NIGHTLY_BUILD_TYPE="Debug"
            )
            self.assertEqual(result.returncode, 2, channel)
            self.assertIn("requires YAZE_NIGHTLY_BUILD_TYPE=RelWithDebInfo", result.stderr)
        result, _, _ = self.config(YAZE_CHANNEL="dev", YAZE_NIGHTLY_BUILD_TYPE="Debug")
        self.assertEqual(result.returncode, 0, result.stderr)


class ChangesFileTest(unittest.TestCase):
    def changes(self, release_dir, repo, *extra, channel="daily"):
        result = run(
            [str(INSTALLER), "--write-changes", str(release_dir), str(repo), *extra],
            {"YAZE_CHANNEL": channel},
        )
        self.assertEqual(result.returncode, 0, result.stderr)
        return (release_dir / "CHANGES.txt").read_text()

    def test_lists_commits_since_previous_release(self):
        with tempfile.TemporaryDirectory() as tmp:
            repo, commits = make_repo(Path(tmp), 4)
            release = Path(tmp) / "release"
            release.mkdir()
            text = self.changes(release, repo, commits[1])
            self.assertIn("# channel=daily", text)
            self.assertIn(f"# previous={commits[1]}", text)
            self.assertIn("change 3", text)
            self.assertIn("change 2", text)
            self.assertNotIn("change 1", text)

    def test_unchanged_commit_is_reported(self):
        with tempfile.TemporaryDirectory() as tmp:
            repo, commits = make_repo(Path(tmp), 2)
            release = Path(tmp) / "release"
            release.mkdir()
            text = self.changes(release, repo, commits[-1])
            self.assertIn("No changes since the previous daily release", text)

    def test_first_release_falls_back_to_recent_commits(self):
        with tempfile.TemporaryDirectory() as tmp:
            repo, _ = make_repo(Path(tmp), 30)
            release = Path(tmp) / "release"
            release.mkdir()
            text = self.changes(release, repo)
            self.assertIn("# previous=none (last 25 commits)", text)
            body = [line for line in text.splitlines() if not line.startswith("#")]
            self.assertEqual(len(body), 25)
            self.assertIn("change 29", body[0])

    def test_unknown_previous_commit_falls_back(self):
        with tempfile.TemporaryDirectory() as tmp:
            repo, _ = make_repo(Path(tmp), 3)
            release = Path(tmp) / "release"
            release.mkdir()
            text = self.changes(release, repo, "0" * 40)
            self.assertIn("previous=none", text)
            self.assertIn("change 0", text)

    def test_groups_conventional_commits(self):
        with tempfile.TemporaryDirectory() as tmp:
            repo = Path(tmp) / "repo"
            repo.mkdir()
            git(repo, "init", "-q")
            commits = []
            for idx, msg in enumerate([
                "baseline commit",
                "feat(ui): add update card",
                "fix: guard dirty rollback",
                "refactor(core)!: simplify channel check",
                "docs: mention autobuild",
            ]):
                (repo / "file.txt").write_text(f"{idx}\n")
                git(repo, "add", "file.txt")
                git(repo, "commit", "-q", "-m", msg)
                commits.append(git(repo, "rev-parse", "HEAD"))
            release = Path(tmp) / "release"
            release.mkdir()
            text = self.changes(release, repo, commits[0])
            self.assertIn("## Features\n", text)
            self.assertIn("## Fixes\n", text)
            self.assertIn("## Refactors\n", text)
            self.assertIn("## Other\n", text)
            self.assertLess(text.index("## Features"), text.index("feat(ui): add update card"))
            self.assertLess(text.index("## Fixes"), text.index("fix: guard dirty rollback"))
            self.assertLess(text.index("## Refactors"), text.index("refactor(core)!: simplify channel check"))
            self.assertLess(text.index("## Other"), text.index("docs: mention autobuild"))
            self.assertNotIn("baseline commit", text)


@unittest.skipUnless(Path("/usr/bin/ditto").exists(), "promotion uses macOS ditto")
class PromoteChannelTest(unittest.TestCase):
    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self._tmp.cleanup)
        self.root = Path(self._tmp.name)
        self.repo, self.commits = make_repo(self.root, 3)
        self.channels = self.root / "channels"
        self.apps = self.root / "apps"
        self.env = {
            "YAZE_CHANNEL_ROOT": str(self.channels),
            "YAZE_NIGHTLY_APP_DIR": str(self.apps),
            "YAZE_PROMOTE_CODESIGN": "true",
        }

    def make_dev_release(self, build_type="RelWithDebInfo", dirty="false", binary=FAKE_BINARY):
        commit = self.commits[-1]
        release = self.channels / "dev" / "releases" / "20260101-000000.fixture"
        macos = release / "yaze.app" / "Contents" / "MacOS"
        macos.mkdir(parents=True)
        (macos / "yaze").write_text(binary)
        (macos / "yaze").chmod(0o755)
        (release / "z3ed").write_text(binary)
        (release / "z3ed").chmod(0o755)
        os.symlink(macos / "yaze", release / "yaze")
        (release / "BUILD_INFO.txt").write_text(
            f"commit={commit}\ndescribe=v0.8.0-gfixture\nversion=0.8.0\n"
            f"dirty={dirty}\nsource_repo={self.repo}\nbuild_type={build_type}\n"
            "installed_at=2026-01-01T00:00:00Z\n"
        )
        with (release / "BUILD_INFO.txt").open("a") as info:
            for name, key in (("z3ed", "cli_sha256"), ("yaze", "binary_sha256")):
                info.write(f"{key}={hashlib.sha256((release / name).read_bytes()).hexdigest()}\n")
        (release / "manifest.json").write_text(
            json.dumps({"name": "yaze", "git_sha": commit[:9], "build_type": build_type})
        )
        os.symlink(release, self.channels / "dev" / "current")
        return release

    def test_build_override_cannot_veto_a_valid_daily_release(self):
        self.make_dev_release()
        self.env["YAZE_BUILD_CHANNEL"] = "dev"
        result = self.promote("--defer-gateway")
        self.assertEqual(result.returncode, 0, result.stderr)
        cli = self.channels / "daily/current/z3ed"
        self.assertIn("· daily ·", run([str(cli), "--version"]).stdout)

    def test_build_override_cannot_mask_a_mislabeled_release(self):
        self.make_dev_release(binary=FAKE_BINARY.replace('channel="$value"', 'channel=dev'))
        self.env["YAZE_BUILD_CHANNEL"] = "daily"
        result = self.promote("--defer-gateway")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("does not report channel 'daily'", result.stderr)
        self.assertFalse((self.channels / "daily/current").exists())

    def test_refuses_changed_source_cli_before_activation(self):
        release = self.make_dev_release()
        with (release / "z3ed").open("a") as handle:
            handle.write("# changed after qualification\n")
        result = self.promote()
        self.assertNotEqual(result.returncode, 0)
        self.assertFalse((self.channels / "daily/current").exists())

    def test_refused_pixel_check_preserves_daily(self):
        self.make_dev_release()
        prefix = self.channels / "daily"
        prefix.mkdir()
        hook = prefix / "verify-render"
        hook.write_text("#!/bin/sh\nexit 1\n")
        hook.chmod(0o755)
        self.assertNotEqual(self.promote().returncode, 0)
        self.assertFalse((prefix / "current").exists())

    def promote(self, *args):
        return run([str(PROMOTER), *args], self.env)

    def test_desktop_only_promotion_reports_gateway_deferral(self):
        self.make_dev_release()
        for _ in range(2):
            result = self.promote("--defer-gateway")
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertIn("Gateway unchanged", result.stdout)
            self.assertTrue((self.channels / "daily/current/z3ed").is_file())

    def test_promotes_dev_to_daily_with_receipts(self):
        dev_release = self.make_dev_release()
        result = self.promote("--from", "dev", "--to", "daily")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

        current = self.channels / "daily" / "current"
        self.assertTrue(current.is_symlink())
        release = current.resolve()
        info = (release / "BUILD_INFO.txt").read_text()
        self.assertIn("channel=daily", info)
        self.assertIn("promoted_from=dev", info)
        self.assertIn(f"commit={self.commits[-1]}", info)
        self.assertIn("build_type=RelWithDebInfo", info)
        self.assertRegex(info, r"binary_sha256=[0-9a-f]{64}")
        self.assertRegex(info, r"cli_sha256=[0-9a-f]{64}")
        self.assertEqual(json.loads((release / "manifest.json").read_text())["channel"], "daily")
        changes = (release / "CHANGES.txt").read_text()
        self.assertIn("# channel=daily", changes)
        self.assertIn("change 2", changes)

        version = run([str(current / "z3ed"), "--version"]).stdout
        self.assertIn("· daily ·", version)
        self.assertTrue((self.apps / "Yaze Daily.app").is_symlink())
        self.assertEqual(
            Path(os.readlink(release / "yaze")).resolve(),
            (release / "yaze.app/Contents/MacOS/yaze").resolve(),
        )
        # The source channel is untouched.
        self.assertNotIn("channel=daily", (dev_release / "BUILD_INFO.txt").read_text())
        self.assertIn("· dev ·", run([str(dev_release / "z3ed"), "--version"]).stdout)

    def test_promotion_is_idempotent_and_chains_changes(self):
        self.make_dev_release()
        first = self.promote()
        self.assertEqual(first.returncode, 0, first.stderr)
        first_release = (self.channels / "daily" / "current").resolve()
        again = self.promote()
        self.assertEqual(again.returncode, 0, again.stderr)
        self.assertIn("already at", again.stdout)
        self.assertEqual((self.channels / "daily" / "current").resolve(), first_release)

        # A newer dev release lists only the commits since the daily one.
        (self.repo / "file.txt").write_text("next\n")
        git(self.repo, "add", "file.txt")
        git(self.repo, "commit", "-q", "-m", "change 3")
        newest = git(self.repo, "rev-parse", "HEAD")
        dev = self.channels / "dev" / "releases" / "20260102-000000.fixture"
        shutil.copytree(first_release, dev, symlinks=True)
        info = (dev / "BUILD_INFO.txt").read_text().splitlines()
        info = [
            f"commit={newest}" if line.startswith("commit=") else line
            for line in info
            if not line.startswith(("channel=", "promoted_"))
        ]
        (dev / "BUILD_INFO.txt").write_text("\n".join(info) + "\n")
        manifest = json.loads((dev / "manifest.json").read_text())
        manifest.pop("channel")
        manifest["git_sha"] = newest[:9]
        (dev / "manifest.json").write_text(json.dumps(manifest))
        (self.channels / "dev" / "current").unlink()
        os.symlink(dev, self.channels / "dev" / "current")

        alias = self.apps / "Yaze Daily.app"
        before = alias.lstat()
        second = self.promote()
        self.assertEqual(second.returncode, 0, second.stdout + second.stderr)
        self.assertEqual(alias.lstat().st_ctime_ns, before.st_ctime_ns)
        changes = (self.channels / "daily" / "current" / "CHANGES.txt").read_text()
        self.assertIn(f"# previous={self.commits[-1]}", changes)
        self.assertIn("change 3", changes)
        self.assertNotIn("change 2", changes)

    def test_refuses_debug_and_dirty_builds(self):
        self.make_dev_release(build_type="Debug")
        result = self.promote()
        self.assertEqual(result.returncode, 2)
        self.assertIn("only RelWithDebInfo promotes", result.stderr)
        self.assertFalse((self.channels / "daily" / "current").exists())

    def test_refuses_dirty_builds(self):
        self.make_dev_release(dirty="true")
        result = self.promote()
        self.assertEqual(result.returncode, 2)
        self.assertIn("dirty", result.stderr)

    def test_verify_release_checks_channel(self):
        self.make_dev_release()
        self.assertEqual(self.promote().returncode, 0)
        daily = (self.channels / "daily" / "current").resolve()
        ok = run([str(INSTALLER), "--verify-release", str(daily), self.commits[-1]],
                 {"YAZE_EXPECT_CHANNEL": "daily"})
        self.assertEqual(ok.returncode, 0, ok.stderr)
        bad = run([str(INSTALLER), "--verify-release", str(daily), self.commits[-1]],
                  {"YAZE_EXPECT_CHANNEL": "release"})
        self.assertEqual(bad.returncode, 1)
        self.assertIn("Channel mismatch", bad.stderr)
        manifest = json.loads((daily / "manifest.json").read_text())
        manifest["channel"] = "dev"
        (daily / "manifest.json").write_text(json.dumps(manifest))
        split = run([str(INSTALLER), "--verify-release", str(daily), self.commits[-1]])
        self.assertEqual(split.returncode, 1)
        self.assertIn("BUILD_INFO.txt=daily manifest.json=dev", split.stderr)

    def test_rejects_bad_arguments(self):
        self.assertEqual(self.promote("--from", "dev", "--to", "dev").returncode, 2)
        self.assertEqual(self.promote("--to", "dev", "--from", "daily").returncode, 2)
        self.assertEqual(self.promote("--to", "nightly").returncode, 2)


if __name__ == "__main__":
    unittest.main()
