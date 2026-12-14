# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0

"""Exercise the Win32 training runtime before building the release CLI."""

import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile


def is_x86(path):
    with path.open("rb") as file:
        if file.read(2) != b"MZ":
            return False
        file.seek(60)
        file.seek(int.from_bytes(file.read(4), "little"))
        # PE signature and IMAGE_FILE_MACHINE_I386 from the PE/COFF header.
        return file.read(6) == b"PE\0\0\x4c\x01"


def main():
    build = Path("build").resolve()
    build.mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(dir=build) as temp:
        probe = Path(temp) / "probe.cpp"
        probe.write_text("int main() { return 0; }\n", encoding="ascii")
        subprocess.run(["cl", "/nologo", "/O2", "/GL", "/MT", probe.name,
                        "/link", "/LTCG", "/GENPROFILE:EXACT"], cwd=temp, check=True)
        exe = probe.with_suffix(".exe")
        imports = subprocess.check_output(["dumpbin", "/dependents", exe])
        # Host tools are x64. Put only the target runtime beside the training
        # executable, leaving PATH and the compiler/linker architecture intact.
        for name in re.findall(rb"(?im)^\s*(pgort[0-9]+\.dll)\s*$", imports):
            dll = name.decode("ascii")
            tools = Path(os.environ["VCToolsInstallDir"])
            source = next(p for p in tools.rglob(dll) if is_x86(p))
            print(f"Win32 training runtime: {source}", flush=True)
            shutil.copyfile(source, build / dll)
            shutil.copyfile(source, Path(temp) / dll)
        subprocess.run([exe], cwd=temp, check=True)
        if not list(Path(temp).glob("probe*.pgc")):
            raise RuntimeError("Win32 PGO probe did not produce training counts")


if __name__ == "__main__":
    main()
