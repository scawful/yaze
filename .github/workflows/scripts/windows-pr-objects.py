"""Build changed Windows objects for a PR or a named set of project files."""

import argparse
import json
from pathlib import Path
import re
import subprocess


def changed_files():
    # The first parent of GitHub's PR merge is the exact base used for this run.
    raw = subprocess.check_output(
        ["git", "diff", "--no-renames", "--name-only", "-z", "HEAD^1", "HEAD"]
    )
    return {Path(p).resolve() for p in raw.decode().split("\0") if p}


def select(root, database, config, changed, *, require_each=False):
    headers = {
        p
        for p in changed
        if p.suffix.lower() in {".h", ".hh", ".hpp", ".inl", ".inc", ".hxx"}
    }
    names = {p.name for p in headers}
    objects = set()
    matched = set()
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
        selected = source in changed
        if selected:
            matched.add(source)
        # The PR check conservatively includes any matching basename. For a
        # named request, require an actual include from the same folder or a
        # project include root before crediting that header.
        if names and (require_each or not selected) and source.is_file():
            includes = re.findall(
                r'^\s*#\s*include\s*[<"]([^">]+)',
                source.read_text(errors="replace"),
                re.M,
            )
            for include in includes:
                if Path(include).name not in names:
                    continue
                if not require_each:
                    selected = True
                    break
                for folder in (source.parent, root / "src", root / "test", root):
                    path = (folder / include).resolve()
                    if path.is_file():
                        if path in headers:
                            matched.add(path)
                            selected = True
                        break
        if selected:
            objects.add(output.as_posix())
    if not candidates:
        raise ValueError(f"No {config} project objects in compile_commands.json")
    if require_each and changed - matched:
        missing = ", ".join(str(p) for p in sorted(changed - matched))
        raise ValueError(f"No {config} source or direct header consumer for {missing}")
    return sorted(objects)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("build", type=Path)
    parser.add_argument("config")
    parser.add_argument("--jobs", type=int, default=4)
    parser.add_argument("--receipt", type=Path)
    parser.add_argument("--only", nargs="+")
    args = parser.parse_args()
    build, config = args.build, args.config
    database = json.loads((build / "compile_commands.json").read_bytes())
    # Match the resolved sources: Windows temp paths can use short 8.3 names.
    root = Path.cwd().resolve()
    changed = {Path(p).resolve() for p in args.only} if args.only else changed_files()
    if args.only:
        for path in changed:
            if not path.is_file() or not any(
                path.is_relative_to(root / d) for d in ("src", "test")
            ):
                parser.error(f"Not a project source: {path}")
    objects = select(root, database, config, changed, require_each=bool(args.only))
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
                str(args.jobs),
                "--target",
                *objects[start : start + 32],
            ],
            check=True,
        )
    if args.receipt:
        if not objects or not all((build / obj).is_file() for obj in objects):
            raise ValueError("Missing selected object after build")
        commit = subprocess.check_output(["git", "rev-parse", "HEAD"], text=True).strip()
        details = {
            "sha": commit, "config": config, "files": args.only, "objects": objects
        }
        args.receipt.write_text(json.dumps(details), encoding="utf-8")


if __name__ == "__main__":
    main()
