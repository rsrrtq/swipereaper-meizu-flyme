#!/usr/bin/env python3
"""Patch the upstream swipereaperd binary to launch the Flyme event adapter.

Upstream swipereaperd spawns /system/bin/logcat to read the events buffer.
On Flyme the Recents dismissal events use different reason strings, so the
daemon needs to read the log through the srlogcat adapter instead.

The path constant is 18 bytes long, and /data/adb/srlogcat is exactly 18
bytes, so the replacement is byte-for-byte length preserving:

    /system/bin/logcat  ->  /data/adb/srlogcat

Usage:
    python3 adapt/patch-swipereaperd.py bin/swipereaperd
"""

import shutil
import sys
from pathlib import Path

OLD = b"/system/bin/logcat"
NEW = b"/data/adb/srlogcat"

# .rodata starts at virtual address 0x2002d0 / file offset 0x2d0 in this binary,
# so the string sits at file offset 0x8fae.
STRING_OFFSET = 0x8FAE


def main(argv: list[str]) -> int:
    if len(argv) != 2:
        print(f"usage: {argv[0]} <swipereaperd>", file=sys.stderr)
        return 2

    path = Path(argv[1])
    data = bytearray(path.read_bytes())

    hits = [i for i in range(len(data) - len(OLD)) if data[i : i + len(OLD)] == OLD]
    if len(hits) != 1:
        print(f"error: expected exactly one {OLD!r} in {path}, found {len(hits)}", file=sys.stderr)
        return 1

    offset = hits[0]
    if offset != STRING_OFFSET:
        print(f"note: string found at offset 0x{offset:x} (expected 0x{STRING_OFFSET:x})")

    if len(OLD) != len(NEW):
        print("error: replacement must preserve the string length", file=sys.stderr)
        return 1

    data[offset : offset + len(OLD)] = NEW
    path.write_bytes(bytes(data))
    print(f"patched {path}: {OLD.decode()} -> {NEW.decode()} at 0x{offset:x}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv))