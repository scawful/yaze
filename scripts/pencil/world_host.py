"""Login helper. Serve paired project requests and one-use Studio invitations over TLS."""
import hmac
from http.server import BaseHTTPRequestHandler, HTTPServer
import ipaddress
import json
import re
import subprocess
import ssl
import time

from storage import private, prepare
from world_sync import sync, Conflict


def address():
    route = subprocess.run(["/sbin/route", "-n", "get", "default"], capture_output=True, text=True)
    device = re.search(r"interface:\s+(en[0-9]+)\b", route.stdout)
    if not device:
        raise OSError("Waiting for Wi-Fi or Ethernet")
    value = subprocess.run(["/usr/sbin/ipconfig", "getifaddr", device[1]], capture_output=True, text=True)
    if value.returncode:
        raise OSError("Waiting for a LAN address")
    ip = ipaddress.ip_address(value.stdout.strip())
    if not any(ip in ipaddress.ip_network(net) for net in
               ("10.0.0.0/8", "192.168.0.0/16", "172.16.0.0/12")):
        raise OSError("Waiting for a local network")
    return str(ip)


class Handler(BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def do_POST(self):
        if self.path == "/v1/97/studio-pair":
            from studio_link import redeem
            if ("Origin" in self.headers or "Transfer-Encoding" in self.headers
                    or self.headers.get_all("Content-Length") != ["0"]
                    or len(self.headers.get_all("Authorization", [])) != 1):
                return self.send_error(403)
            reply = redeem(private, self.headers.get("Authorization", ""), pair)
            if not reply:
                return self.send_error(403)
            self.reply(json.dumps(reply).encode())
            return
        route = re.fullmatch(r"/v1/([0-9]{1,3})/world", self.path)
        if (not route or int(route[1]) >= 192 or "Origin" in self.headers or
                not hmac.compare_digest(self.headers.get("Authorization", ""),
                                        "Bearer " + pair["token"])):
            return self.send_error(403)
        try:
            size = int(self.headers["Content-Length"])
            if not 0 < size <= 32768:
                raise ValueError()
            result = sync(private, int(route[1]), json.loads(self.rfile.read(size)))
            body = json.dumps(result).encode()
        except Conflict:
            return self.send_error(409)
        except Exception as exc:
            print(type(exc).__name__, flush=True)
            return self.send_error(422)
        self.reply(body)
        print(time.strftime("%H%M%S"), "page", result["area"], "staged", result["staged"], flush=True)

    def reply(self, body):
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Cache-Control", "no-store")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)


class Server(HTTPServer):
    def get_request(self):
        conn, addr = super().get_request()
        conn.settimeout(6)
        return tls.wrap_socket(conn, server_side=True), addr


if __name__ == "__main__":
    prepare()
    pair = json.loads((private / "Mac.json").read_bytes())
    tls = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    tls.minimum_version = ssl.TLSVersion.TLSv1_2
    tls.load_cert_chain(private / "mac.pem", private / "key.pem")
    while True:
        try:
            ip = address()
            with Server((ip, 49719), Handler) as server:
                server.timeout = 15
                print("ready", flush=True)
                while address() == ip:
                    server.handle_request()
        except OSError:
            time.sleep(15)
