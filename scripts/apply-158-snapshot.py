#!/usr/bin/env python3
"""Apply the pinned Chromium 158 HarmonyOS snapshot."""
from pathlib import Path
import sys

from pinned_snapshot import apply as apply_pinned


def apply(src):
    apply_pinned(src, 158)


if __name__ == "__main__":
    apply(Path(sys.argv[1]).resolve())
