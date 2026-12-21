"""Translate only fixed Pencil operations. Never forward a remote command envelope."""

import json


class Conflict(Exception):
    pass


def operation(msg):
    op = msg.get("op")
    if op not in ("read", "navigate", "paint", "select"):
        raise ValueError()
    result = {"op": op}
    if op != "read" or "revision" in msg:
        for key in ("revision", "target"):
            v = msg[key]
            if (
                not isinstance(v, str)
                or len(v) != 64
                or not all(c in "0123456789abcdef" for c in v)
            ):
                raise ValueError()
            result[key] = v
    if op == "navigate":
        for k, a, b in [("x", 0, 8224), ("y", 0, 4096), ("width", 1, 65536)]:
            if type(msg[k]) not in (int, float) or not a <= msg[k] <= b:
                raise ValueError()
            result[k] = msg[k]
    if op == "select":
        for key, limit in [("map", 192), ("brush", 65536)]:
            if key == "brush" and key not in msg:
                continue
            if type(msg[key]) != int or not 0 <= msg[key] < limit:
                raise ValueError()
            result[key] = msg[key]
    if op == "paint":
        cells = msg["cells"]
        if not isinstance(cells, list) or not 1 <= len(cells) <= 1024:
            raise ValueError()
        seen = set()
        rows = []
        for c in cells:
            if not isinstance(c, dict) or len(c) != 4:
                raise ValueError()
            x, y, b, a = [c[k] for k in ("x", "y", "before", "after")]
            if (
                any(type(v) != int for v in (x, y, a, b))
                or not 0 <= x < 32
                or not 0 <= y < 32
                or not 0 <= b < 65536
                or not 0 <= a < 65536
                or a == b
                or (x, y) in seen
            ):
                raise ValueError()
            seen.add((x, y))
            rows.append(f"{x:02x}{y:02x}{b:04x}{a:04x}")
        result["packed"] = "".join(rows)
    return result


def exchange(msg, command):
    def send(payload):
        if (
            payload["op"] == "read"
            and isinstance(msg.get("atlasKey"), str)
            and len(msg["atlasKey"]) == 64
        ):
            payload["atlasKey"] = msg["atlasKey"]
        r = command(8080, dict(command="overworld.pencil", pencil=payload), timeout=5)
        if r.get("status") != "ok" or "pencil" not in r:
            raise Conflict()
        return r["pencil"]

    result = send(operation(msg))
    if result.get("accepted") is True:
        result = send({"op": "read"})
    return result
