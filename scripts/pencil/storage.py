"""A private directory per paired Mac workspace, outside the checkout."""

import os
from pathlib import Path

private = (
    Path(
        os.environ.get("YAZE_PENCIL_HOME", "~/Library/Application Support/Yaze/Pencil")
    )
    .expanduser()
    .resolve()
)


def prepare():
    os.umask(0o077)
    private.mkdir(mode=0o700, parents=True, exist_ok=True)
    if private.stat().st_uid != os.getuid() or private.stat().st_mode & 0o077:
        raise SystemExit("Use a private directory owned by your account (0700).")
