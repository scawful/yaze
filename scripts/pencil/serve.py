import base64, hashlib, hmac, io, json, os, re, secrets, ssl, sys, threading, time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from PIL import Image
from atlas import atlas
import live as pencil
from project_card import project_card

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from yaze_editor_control import command, PROPOSAL_SCHEMA
from storage import private, prepare

original = {}
lock = threading.Lock()
live = {}


class Stale(Exception):
    pass


def identity(s):
    return {
        k: s[k] for k in ["pid", "session_id", "project_path", "rom_path", "rom_sha256"]
    }


def read(area):
    status = command(8080, {"command": "status"}, timeout=4)["state"]
    if (
        identity(status) != identity(original)
        or "overworld.canvas" not in status["visible_panels"]
    ):
        raise Stale()
    r = command(8080, {"command": "overworld.cells.read", "map_id": area}, timeout=4)
    if (
        r.get("status") != "ok"
        or r.get("map_id") != area
        or identity(r["state"]) != identity(original)
    ):
        raise Stale()
    index = {(e["x"], e["y"]): e["tile16"] for e in r["cells"]}
    return [index[i % 32, i // 32] for i in range(1024)]


class Board:
    def __init__(self, area, base):
        self.area = area
        self.file = private / ("draft-%02x.json" % area)
        self.target = secrets.token_hex(16)
        self.revision = secrets.token_hex(16)
        self.base = base
        self.tiles = base[:]
        if self.file.exists():
            d = json.loads(self.file.read_bytes())
            if d["base"] != base:
                raise Stale()
            self.tiles = d["tiles"]
        self.art = atlas(area, list(set(base + self.tiles)))
        self.brush = next(iter(sorted(self.art)))

    def reply(self):
        image = Image.new("RGB", (512, 512))
        for i, t in enumerate(self.tiles):
            image.paste(self.art[t], ((i % 32) * 16, (i // 32) * 16))
        data = io.BytesIO()
        image.save(data, format="PNG", compress_level=2)
        return dict(
            target=self.target,
            revision=self.revision,
            map=self.area,
            brush=self.brush,
            tiles=self.tiles,
            png=base64.b64encode(data.getvalue()).decode(),
        )

    def check(self, msg):
        if msg.get("target") != self.target or msg.get("revision") != self.revision:
            raise Stale()

    def apply(self, msg):
        self.check(msg)
        cells = msg["cells"]
        if not isinstance(cells, list) or not 1 <= len(cells) <= 1024:
            raise ValueError()
        new = self.tiles[:]
        seen = set()
        for c in cells:
            x, y, b, a = [c[k] for k in ("x", "y", "before", "after")]
            if (
                any(type(n) != int for n in (x, y, b, a))
                or not 0 <= x < 32
                or not 0 <= y < 32
                or a not in self.art
                or a == b
            ):
                raise ValueError()
            i = y * 32 + x
            if i in seen or self.tiles[i] != b:
                raise Stale()
            seen.add(i)
            new[i] = a
        tmp = self.file.with_suffix(".tmp")
        tmp.write_text(json.dumps(dict(tiles=new, base=self.base)))
        tmp.replace(self.file)
        self.tiles = new
        self.revision = secrets.token_hex(16)

    def packet(self):
        cells = [
            dict(x=i % 32, y=i // 32, expected=b, proposed=a)
            for i, (b, a) in enumerate(zip(self.base, self.tiles))
            if a != b
        ]
        if not cells:
            raise ValueError()
        return dict(
            schema=PROPOSAL_SCHEMA,
            id="pencil-" + self.target[:12] + "-" + self.revision[:8],
            title="Pencil draft $%02X" % self.area,
            author="Yaze Remote",
            why="Review iPad tile changes",
            map_id=self.area,
            cells=cells,
        )

    def review(self, msg):
        self.check(msg)
        packet = self.packet()
        if read(self.area) != self.base:
            raise Stale()
        path = private / (packet["id"] + ".json")
        raw = json.dumps(packet).encode()
        path.write_bytes(raw)
        response = command(
            8080,
            dict(
                command="proposal.offer",
                path=str(path),
                proposal_sha256=hashlib.sha256(raw).hexdigest(),
                expected=identity(original),
            ),
            timeout=6,
        )
        if response.get("status") != "ok":
            raise Stale()
        return {"offered": True}


def handle(area, route, msg):
    if route == "project" and msg is None:
        return project_card(command)
    if route == "live":
        return pencil.exchange(msg, command)
    if not original:
        raise Stale()
    if not original.get("linked"):
        candidate = command(8080, {"command": "status"}, timeout=4)["state"]
        if any(original[key] != candidate[key] for key in ("project_path", "rom_path")):
            raise Stale()
        if (
            candidate["rom_sha256"]
            != hashlib.sha256((private / "base.sfc").read_bytes()).hexdigest()
        ):
            raise Stale()
        original.update(candidate)
        original["linked"] = True
    if route == "view":
        if msg is not None:
            raise ValueError()
        if identity(
            command(8080, {"command": "status"}, timeout=3)["state"]
        ) != identity(original):
            raise Stale()
        snap = pencil.exchange({"op": "read"}, command)
        current = dict(
            snap["viewport"], map=snap["map"], brush=snap["brush"], matches=0
        )
        mid = current["map"]
        out = handle(mid, "map", None)
        out["viewport"] = current
        board = live[mid]
        brush = current.get("brush")
        if brush is not None and 0 <= brush < 4096:
            if brush not in board.art:
                try:
                    board.art.update(atlas(mid, [brush]))
                except Exception:
                    pass
            if brush in board.art:
                out["brush"] = brush
        print("Matched", mid, current["matches"], flush=True)
        return with_ink(out, board)
    if msg is None:
        tiles = read(area)
        if area not in live:
            live[area] = Board(area, tiles)
        if live[area].base != tiles:
            raise Stale()
    if area not in live:
        raise Stale()
    board = live[area]
    if route == "review":
        return board.review(msg)
    if msg is not None:
        board.apply(msg)
    return with_ink(board.reply(), board)


def with_ink(out, board):
    buff = io.BytesIO()
    board.art[out["brush"]].save(buff, format="PNG")
    out["ink"] = base64.b64encode(buff.getvalue()).decode()
    return out


class Handler(BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def do_GET(self):
        self.process(False)

    def do_POST(self):
        self.process(True)

    def process(self, post):
        if (
            not hmac.compare_digest(
                self.headers.get("Authorization", ""), "Bearer " + pair["token"]
            )
            or "Origin" in self.headers
        ):
            return self.send_error(403)
        m = re.fullmatch("/v1/([0-9]{1,3})/(map|review|view|live|project)", self.path)
        if (
            not m
            or int(m[1]) >= 192
            or (not post and m[2] not in ("map", "view", "project"))
        ):
            return self.send_error(404)
        try:
            size = int(self.headers.get("Content-Length", 0))
            if size < 0 or size > 98304 or post != (size > 0):
                raise ValueError()
            msg = json.loads(self.rfile.read(size)) if size else None
            if post and not isinstance(msg, dict):
                raise ValueError()
            with lock:
                out = json.dumps(handle(int(m[1]), m[2], msg)).encode()
        except (Stale, pencil.Conflict):
            return self.send_error(409)
        except Exception as e:
            print(type(e).__name__, flush=True)
            return self.send_error(422)
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Cache-Control", "no-store")
        self.send_header("Content-Length", str(len(out)))
        self.end_headers()
        self.wfile.write(out)
        if m[2] != "live" or msg.get("op") != "read" or not msg.get("revision"):
            print(
                time.strftime("%H%M%S"),
                m[2],
                (msg or {}).get("op", "read") if m[2] == "live" else "ok",
                flush=True,
            )


class Server(ThreadingHTTPServer):
    daemon_threads = True

    def get_request(self):
        s, addr = super().get_request()
        s.settimeout(6)
        return tls.wrap_socket(s, server_side=True, do_handshake_on_connect=False), addr


if __name__ == "__main__":
    prepare()
    if (private / "snapshot.json").exists():
        original.update(json.loads((private / "snapshot.json").read_bytes())["state"])
    pair = json.loads((private / "Mac.json").read_bytes())
    tls = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    tls.minimum_version = ssl.TLSVersion.TLSv1_2
    tls.load_cert_chain(private / "mac.pem", private / "key.pem")
    with Server((pair["host"], 49718), Handler) as server:
        end = time.monotonic() + 4 * 3600
        server.timeout = 2
        print("ready", flush=True)
        while time.monotonic() < end:
            server.handle_request()
