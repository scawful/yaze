"""Run with /usr/bin/python3 on macOS. Uses a disposable non-GUI executable."""
import copy
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import time
import unittest
from types import SimpleNamespace

import yaze_update_resume as resume

HERE = Path(__file__).resolve().parent


class DungeonResumeTest(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.bundle = self.root / "Oracle Fixture & Rooms.yazeproj"
        self.bundle.mkdir()
        self.project = self.bundle / "project.yaze"
        self.project.touch()
        self.state = dict(pid=123, session_id=1, session_count=1, room=258,
                          project_path=str(self.project), rom_path="/fixture.sfc",
                          rom_sha256="1" * 64, rom_dirty=False, unsaved=False,
                          pending_action=False,
                          sessions=[dict(session_id=1, active=True, loaded=True,
                                         project_path=str(self.project), rom_path="/fixture.sfc",
                                         rom_dirty=False, unsaved=False)])

    def test_dirty_wrong_session_and_room(self):
        for key, value in (("pid", 456), ("session_count", 2), ("unsaved", True),
                           ("pending_action", True), ("room", True), ("room", -1),
                           ("rom_sha256", None)):
            with self.subTest(key=key), self.assertRaises((ValueError, TypeError)):
                resume.check_state({**self.state, key: value}, 123, str(self.bundle), 258)
        state = copy.deepcopy(self.state)
        state["sessions"][0]["active"] = False
        with self.assertRaises(ValueError):
            resume.check_state(state, 123, str(self.bundle), None)
        with self.assertRaises(ValueError):
            resume.check_state(self.state, 123, str(self.bundle), 18)

    def test_receipt_binding_and_expiry(self):
        args = SimpleNamespace(pid=123, project=str(self.bundle))
        record = dict(pid=123, project=resume.descriptor(self.project),
                      mono=time.clock_gettime(time.CLOCK_MONOTONIC), wall=time.time())
        self.assertTrue(resume.matches(record, args))
        for key, value in (("pid", 124), ("project", str(self.root)),
                           ("mono", time.clock_gettime(time.CLOCK_MONOTONIC) - resume.TTL - 1),
                           ("wall", time.time() + 10)):
            with self.subTest(key=key):
                self.assertFalse(resume.matches({**record, key: value}, args))

    def test_reused_pid_or_unrelated_updater_cannot_consume(self):
        directory = resume.private_directory(self.root)
        args = SimpleNamespace(root=self.root, project=str(self.bundle),
                               pid=os.getpid(), updater_pid=os.getpid())
        parent_generation = resume.generations(args.updater_pid)[1]
        for pid, generation in ((os.getpid(), parent_generation),
                                (2**30, parent_generation + 1)):
            with self.subTest(pid=pid):
                args.pid = pid
                path = directory / f"armed-{pid}.json"
                path.write_text(json.dumps(dict(pid=pid, project=resume.descriptor(self.project),
                    generation=generation, room=258, mono=time.clock_gettime(time.CLOCK_MONOTONIC),
                    wall=time.time())))
                with self.assertRaises(ValueError):
                    resume.consume(args)
                self.assertFalse(path.exists())

    def test_forked_updater_consumes_after_editor_exit(self):
        app = self.root / "Managed Fixture.app"
        exe = app / resume.BINARY
        exe.parent.mkdir(parents=True)
        shutil.copy("/usr/bin/perl", exe)
        owner = self.root / "editor.pl"
        owner.write_text("""
use IO::Socket::INET;
$| = 1;
my $listener = IO::Socket::INET->new(LocalAddr=>'127.0.0.1', LocalPort=>0,
                                      Proto=>'tcp', Listen=>1) or die $!;
print $listener->sockport, "\\n";
my $client = $listener->accept or die $!;
my $length = 0;
while (my $line = <$client>) {
    $length = $1 if $line =~ /^Content-Length: (\\d+)/i;
    last if $line eq "\\r\\n";
}
read($client, my $request, $length);
open(my $file, '<', $ARGV[0]) or die $!;
local $/; my $reply = <$file>; close $file;
print $client "HTTP/1.1 200 OK\\r\\nContent-Length: ", length($reply),
              "\\r\\nConnection: close\\r\\n\\r\\n", $reply;
close $client; close $listener;
read(STDIN, my $go, 1) == 1 or exit;
my $old_pid = $$;
my $child = fork(); defined $child or die $!;
exit if $child;
exec('/bin/bash', @ARGV[1..$#ARGV], "$old_pid") or die $!;
""")
        child = self.root / "updater.sh"
        child.write_text("""
set -eu
source "$1"
APP_DST="$2"; ORACLE_YAZE_LINK="$3"; QUAL_ROOT="$4"
project="$5"; release="$6"; output="$7"; pid="$8"
for ((i=0;i<250;i++)); do [[ ! -e "$release" ]] || break; sleep 0.02; done
[[ -e "$release" ]]
room=$(room_helper consume "$pid" "$project" "$$")
function /usr/bin/open { printf '%s\\n' "$@" > "$output"; }
relaunch_app "$project" "$room"
""")
        root = self.root / "qualified"
        reply = self.root / "state.json"
        release, output = self.root / "release", self.root / "open.argv"
        alias = self.root / "no alias"
        with subprocess.Popen([exe, owner, reply, child, HERE / "yaze-update.sh",
                               app, alias, root, self.bundle, release, output],
                              stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True) as proc:
            try:
                port = int(proc.stdout.readline())
                self.state["pid"] = proc.pid
                reply.write_text(json.dumps(dict(protocol="yaze-editor-control/v1",
                    status="ok", command="status", state=self.state)))
                args = SimpleNamespace(installed=app, oracle=alias, root=root.resolve(),
                                       port=None, room=None, project=None)
                self.assertEqual(resume.listen_port(proc.pid, port), port)
                resume.arm(args)
                proc.stdin.write("x")
                proc.stdin.flush()
                proc.wait(timeout=5)
                release.touch()
                for _ in range(250):
                    if output.exists():
                        break
                    time.sleep(0.02)
                self.assertEqual(output.read_text().splitlines(), [
                    "-a", str(app), "--args", f"--rom_file={self.bundle}",
                    "--editor=Dungeon", "--room=258"])
                self.assertEqual(list((root / ".dungeon-resume").iterdir()), [])
            finally:
                if proc.poll() is None:
                    proc.terminate()
                release.touch()


if __name__ == "__main__":
    unittest.main()
