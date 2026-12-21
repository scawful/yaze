import live, json

token = "b" * 64


def op(k, **kw):
    return dict(op=k, target=token, revision=token, **kw)


cells = [dict(x=i % 32, y=i // 32, before=0, after=65535) for i in range(1024)]
full = op("paint", cells=cells)
result = live.operation(full)
assert len(result["packed"]) == 12288
assert len(json.dumps(dict(command="overworld.pencil", pencil=result))) < 16384
bad = [
    op("undo"),
    op("project.save"),
    op("paint", cells=[]),
    op("paint", cells=cells + [cells[0]]),
    op("paint", cells=[cells[0]] * 2),
    op("navigate", x=float("nan"), y=0, width=4),
    op("select", map=-1),
    op("select", map=True),
]
for msg in bad:
    try:
        live.operation(msg)
        raise AssertionError(msg["op"])
    except ValueError:
        pass
calls = []


def stub(port, body, timeout):
    assert body["command"] == "overworld.pencil" and port == 8080
    calls.append(body["pencil"]["op"])
    return {
        "status": "ok",
        "pencil": {"accepted": True} if calls[-1] != "read" else {"same": True},
    }


for msg in [
    op("paint", cells=cells),
    op("select", map=55, brush=101),
    op("navigate", x=4000, y=100, width=820),
]:
    calls.clear()
    assert live.exchange(msg, stub) == {"same": True} and calls == [msg["op"], "read"]
print("OK 1024 cell envelope, 8 rejection cases, 3 UI routes and readback")
