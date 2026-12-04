#!/usr/bin/env python3
"""Reject new ImGui debt per file while reporting inherited debt separately.

Patterns and exclusions come from imgui-literal-audit.sh so the standalone
whole-tree audit and the PR regression gate classify the same source text.
"""
import argparse
from pathlib import Path
import re
import subprocess


def git(*args):
    return subprocess.check_output(['git', *args])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--base-ref', required=True)
    parser.add_argument('--root', required=True)
    parser.add_argument('--pattern', action='append', required=True)
    parser.add_argument('--exclude', action='append', default=[])
    args = parser.parse_args()
    base = git('rev-parse', '--verify', args.base_ref + '^{commit}').decode().strip()
    previous = set(git('ls-tree', '-r', '--name-only', '-z', base).decode().split('\0'))
    changed = set(git('diff', '--name-only', '--diff-filter=ACMRT', '-z',
                      base, '--', args.root).decode().split('\0'))
    changed.update(git('ls-files', '--others', '--exclude-standard', '-z',
                       '--', args.root).decode().split('\0'))
    failed = False
    for name in sorted(changed - {''}):
        path = Path(name)
        if path.suffix not in {'.cc', '.h'} or path.name in args.exclude:
            continue
        before = git('show', f'{base}:{name}').decode() if name in previous else ''
        after = path.read_text()
        for pattern in args.pattern:
            old_count = len(re.findall(pattern, before))
            new_count = len(re.findall(pattern, after))
            if new_count > old_count:
                print(f'{name}: {pattern} increases {old_count} -> {new_count}')
                failed = True
    if not failed:
        print(f'imgui-debt-delta: no per-file increases in {args.root}')
    return int(failed)


if __name__ == '__main__':
    raise SystemExit(main())
