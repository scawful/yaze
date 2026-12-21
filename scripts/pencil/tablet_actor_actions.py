"""Source evidence for the tablet. No assembly execution or implicit fallthrough."""
import hashlib
import re


def actor_script(sprite, path, source):
    """Input is comment-stripped by dialogue_library with original line numbers."""
    tables = re.findall(r"%SpriteJumpTable\(([^()]*)\)", source)
    states = [s.strip() for s in tables[0].split(",")] if len(tables) == 1 else []
    if any(not re.fullmatch(r"\w+", s) for s in states):
        states = []
    label = "Unknown"
    events = []
    for line, text in enumerate(source.splitlines(), 1):
        match = re.match(r"^\s*(\w+):", text)
        if match:
            label = match[1]
        for call in re.finditer(
            r"%(Show(?:Unconditional|Solicited|OnContact)Message|GotoAction)"
            r"\(\s*(\$[0-9a-fA-F]+|\d+)\s*\)", text
        ):
            literal = call[2]
            value = int(literal[1:], 16) if literal.startswith("$") else int(literal)
            if value > 65535:
                continue
            if call[1] == "GotoAction":
                target = states[value] if value < len(states) else None
                events.append(dict(line=line, state=label, kind="action", value=value,
                                   target=target))
            else:
                events.append(dict(line=line, state=label, kind=call[1], value=value))
        for name in re.findall(r"\b(?:JSR|JSL)\s+(\w*(?:Drop|GiveItem|SpawnDynamically)\w*)", text):
            events.append(dict(line=line, state=label, kind="call", target=name))
    return dict(sprite=sprite, path=path, digest=hashlib.sha256(source.encode()).hexdigest(),
                events=events)
