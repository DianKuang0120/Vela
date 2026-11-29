#!/usr/bin/env python3
"""Print the TWRP/OrangeFox ATS offset from /persist/time/ats_2.

Read-only: debugfs opens the partition without -w and only runs "cat".
Never mount or write the persist partition.

Usage:
    sudo python3 tools/rtc_offset.py
    ./pack.sh BASE FD 0 "$(sudo python3 tools/rtc_offset.py)" 28800 0
"""
from __future__ import annotations

import argparse
import struct
import subprocess
import sys


def read_ats(device: str, path: str = "/time/ats_2") -> int:
    result = subprocess.run(
        ["debugfs", "-R", f"cat {path}", device],
        check=False,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
    )
    if result.returncode != 0 or len(result.stdout) < 8:
        message = result.stderr.decode(errors="replace").strip()
        if "Permission denied" in message or result.returncode != 0:
            raise SystemExit(
                f"cannot read {device}{path} read-only ({message or 'debugfs failed'}); "
                "run this helper with sudo"
            )
    return struct.unpack("<Q", result.stdout[:8])[0]


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--device", default="/dev/block/by-name/persist")
    parser.add_argument("--path", default="/time/ats_2")
    args = parser.parse_args()
    print(read_ats(args.device, args.path))


if __name__ == "__main__":
    main()
