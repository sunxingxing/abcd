# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0

"""Check the runtime dependencies of the staged Linux executable."""
import re
import subprocess
import sys


def readelf(option, binary):
    return subprocess.check_output(
        ["readelf", "--wide", option, binary], text=True, encoding="ascii"
    )


def main(binary):
    versions = readelf("--version-info", binary)
    delimiter = "Version needs section"
    if delimiter not in versions:
        raise SystemExit("The Linux release must declare its glibc requirements")
    needs = versions.split(delimiter, 1)[1]
    symbols = re.findall(r"Name: (GLIBC_\S+)", needs)
    if not symbols:
        raise SystemExit("The Linux release has no versioned glibc requirements")
    for symbol in sorted(set(symbols)):
        match = re.fullmatch(r"GLIBC_(\d+)\.(\d+)(?:\.(\d+))?", symbol)
        if match is None or tuple(int(part or 0) for part in match.groups()) > (2, 34, 0):
            raise SystemExit(f"Unsupported glibc requirement: {symbol}")

    libraries = set(re.findall(r"\(NEEDED\).*\[([^]]+)\]", readelf("--dynamic", binary)))
    glibc_libraries = {
        "libc.so.6", "libm.so.6", "libdl.so.2", "libpthread.so.0", "librt.so.1",
        "ld-linux-x86-64.so.2", "ld-linux-aarch64.so.1",
    }
    if unexpected := libraries - glibc_libraries:
        raise SystemExit(f"Unexpected shared libraries: {', '.join(sorted(unexpected))}")
    print("Verified glibc <= 2.34 and system-only shared dependencies")


if __name__ == "__main__":
    main(sys.argv[1])
