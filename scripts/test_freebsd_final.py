#!/usr/bin/env python3
"""Run the shared SSH/VFS/et0 end-to-end test against the final image."""
import sys
from pathlib import Path

from test_freebsd_ssh import main

HERE = Path(__file__).resolve().parent.parent

if __name__ == "__main__":
    if "--label" not in sys.argv:
        sys.argv += ["--label", "Final"]
    if "--fw" not in sys.argv:
        sys.argv += ["--fw", str(HERE / "build" / "freebsd.elf")]
    main()
