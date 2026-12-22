"""Build changed Windows objects and direct header consumers from the PR merge."""

import json
from pathlib import Path
import re
import subprocess
import sys


def changed_files():
    # The first parent of GitHub's PR merge is the exact base used for this run.
    raw = subprocess.check_output(
        ["git", "diff", "--no-renames", "--name-only", "-z", "HEAD^1", "HEAD"]
    )
    return {Path(p).resolve() for p in raw.decode().split("\0") if p}


def select(root, database, config, changed):
    headers = {
        p
        for p in changed
        if p.suffix.lower() in {".h", ".hh", ".hpp", ".inl", ".inc", ".hxx"}
    }
    names = {p.name for p in headers}
    objects = set()
    candidates = 0
    for row in database:
        base = Path(row["directory"])
        source = (base / row["file"]).resolve()
        if not any(source.is_relative_to(root / folder) for folder in ("src", "test")):
            continue
        output = (base / row["output"]).resolve().relative_to(base.resolve())
        if config not in output.parts:
            continue
        candidates += 1
        if source not in changed:
            if not names or not source.is_file():
                continue
            includes = re.findall(
                r'^\s*#\s*include\s*[<"]([^">]+)',
                source.read_text(errors="replace"),
                re.M,
            )
            if not any(Path(i).name in names for i in includes):
                continue
        objects.add(output.as_posix())
    if not candidates:
        raise ValueError(f"No {config} project objects in compile_commands.json")
    return sorted(objects)


if __name__ == "__main__":
    build = Path(sys.argv[1])
    config = sys.argv[2]
    database = json.loads((build / "compile_commands.json").read_bytes())
    # Match the resolved sources: Windows temp paths can use short 8.3 names.
    objects = select(Path.cwd().resolve(), database, config, changed_files())
    print(
        f"Selected {len(objects)} Windows objects. Configuration checked.", flush=True
    )
    # Bound command length on Windows. Ninja resolves generated prerequisites.
    for start in range(0, len(objects), 32):
        subprocess.run(
            [
                "cmake",
                "--build",
                str(build),
                "--config",
                config,
                "--parallel",
                "4",
                "--target",
                *objects[start : start + 32],
            ],
            check=True,
        )
