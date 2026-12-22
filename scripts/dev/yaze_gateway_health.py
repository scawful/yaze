"""Verify the launchd gateway even when the editor also uses port 8080."""
import configparser
import hashlib
import http.client
import ipaddress
import json
from pathlib import Path
import re
import subprocess
import sys
import time


def command(*args):
    return subprocess.run(args, capture_output=True, text=True, timeout=3).stdout


def service_pid(service):
    result = command("/bin/launchctl", "print", service)
    match = re.search(r"^\s*pid = ([1-9]\d*)\s*$", result, re.M)
    if not match:
        raise ValueError("gateway is not running under launchd")
    return match[1]


def local_address(bind):
    # Never use remembered pairing addresses or proxies as a health target.
    if bind in ("0.0.0.0", ""):
        for interface in ("en0", "en1"):
            ip = command("/usr/sbin/ipconfig", "getifaddr", interface).strip()
            if ip:
                return str(ipaddress.IPv4Address(ip))
        return "127.0.0.1"
    if bind in ("localhost", "127.0.0.1"):
        return "127.0.0.1"
    if bind not in re.findall(r"^\s*inet (\S+)", command("/sbin/ifconfig", "-a"), re.M):
        raise ValueError("gateway must be bound to a local IPv4 address")
    return str(ipaddress.IPv4Address(bind))


def verify_peer(sock, pid):
    # A LISTEN socket alone is insufficient. A more specific bind can win.
    local, remote = sock.getsockname(), sock.getpeername()
    expected = f"n{remote[0]}:{remote[1]}->{local[0]}:{local[1]}"
    for _ in range(5):
        names = command("/usr/sbin/lsof", "-nP", "-a", "-p", pid,
                        f"-iTCP:{remote[1]}", "-sTCP:ESTABLISHED", "-Fn")
        if expected in names.splitlines():
            return
        time.sleep(0.05)
    raise ValueError("the connected socket does not belong to the gateway")


def verify_health(health, project, release=None):
    if not isinstance(health, dict) or health.get("service") != "z3ed":
        raise ValueError("wrong service, expected z3ed")
    if health.get("auth_required") is not True:
        raise ValueError("gateway authentication is disabled")
    if health.get("status") != "ok" or health.get("stale") is not False:
        raise ValueError("gateway is stale or unhealthy")
    cfg = configparser.ConfigParser(interpolation=None, strict=False)
    cfg.read_string(Path(project).read_text())
    rom = Path(project).parent / cfg.get("files", "rom_filename")
    saved = hashlib.sha1(rom.read_bytes()).hexdigest()
    expected = cfg.get("rom", "expected_hash", fallback="").strip().lower()
    if (expected and expected != saved) or health.get("rom_sha1") != saved:
        raise ValueError("gateway ROM, saved file and project descriptor disagree")
    if release:
        info = dict(line.split("=", 1) for line in
                    (Path(release) / "BUILD_INFO.txt").read_text().splitlines()
                    if "=" in line)
        sha = health.get("git_sha", "")
        if (health.get("build_channel") != "daily" or
                not isinstance(sha, str) or not re.fullmatch("[0-9a-f]{7,40}", sha)
                or not info.get("commit", "").startswith(sha)):
            raise ValueError("gateway does not match the promoted Daily release")


def probe(service, bind, port, project, release=None):
    pid = service_pid(service)
    connection = http.client.HTTPConnection(local_address(bind), int(port), timeout=5)
    try:
        connection.connect()
        verify_peer(connection.sock, pid)
        connection.request("GET", "/api/v1/health")
        response = connection.getresponse()
        if response.status != 200:
            raise ValueError(f"gateway health returned HTTP {response.status}")
        result = json.loads(response.read(65536))
    finally:
        connection.close()
    if service_pid(service) != pid:
        raise ValueError("gateway restarted during health check")
    verify_health(result, project, release)
    return result


if __name__ == "__main__":
    try:
        print(json.dumps(probe(*sys.argv[1:]), separators=(",", ":")))
    except (OSError, ValueError, configparser.Error, http.client.HTTPException,
            subprocess.SubprocessError) as exc:
        sys.exit(f"Gateway check failed: {exc}")
