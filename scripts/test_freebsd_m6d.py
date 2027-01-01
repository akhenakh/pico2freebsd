#!/usr/bin/env python3
"""Run the shared SSH/VFS/et0 end-to-end test against the final M6d image."""
import sys
from pathlib import Path

from test_freebsd_m6c import main

HERE = Path(__file__).resolve().parent.parent

if __name__ == "__main__":
    if "--label" not in sys.argv:
        sys.argv += ["--label", "M6d"]
    if "--fw" not in sys.argv:
        sys.argv += ["--fw", str(HERE / "build" / "freebsd.elf")]
    main()
