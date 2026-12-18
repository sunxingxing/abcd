# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0

"""Exercise the Windows training runtime before building the release CLI."""

import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile


def pe_machine(path):
    with path.open("rb") as file:
        if file.read(2) != b"MZ":
            return None
        file.seek(60)
        file.seek(int.from_bytes(file.read(4), "little"))
        if file.read(4) != b"PE\0\0":
            return None
        return int.from_bytes(file.read(2), "little")


def main():
    build = Path("build").resolve()
    build.mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(dir=build) as temp:
        probe = Path(temp) / "probe.cpp"
        probe.write_text("int main() { return 0; }\n", encoding="ascii")
        subprocess.run(["cl", "/nologo", "/O2", "/GL", "/MT", probe.name,
                        "/link", "/LTCG", "/GENPROFILE:EXACT"], cwd=temp, check=True)
        exe = probe.with_suffix(".exe")
        machine = pe_machine(exe)
        if machine not in (0x14c, 0x8664):
            raise RuntimeError("Expected x86 or x64 Windows probe")
        imports = subprocess.check_output(["dumpbin", "/dependents", exe])
        # Host tools are x64. Put only the target runtime beside the training
        # executable, leaving PATH and the compiler/linker architecture intact.
        for name in re.findall(rb"(?im)^\s*(pgort[0-9]+\.dll)\s*$", imports):
            dll = name.decode("ascii")
            tools = Path(os.environ["VCToolsInstallDir"])
            source = next(p for p in tools.rglob(dll) if pe_machine(p) == machine)
            print(f"Windows training runtime: {source}", flush=True)
            shutil.copyfile(source, build / dll)
            shutil.copyfile(source, Path(temp) / dll)
        subprocess.run([exe], cwd=temp, check=True)
        if not list(Path(temp).glob("probe*.pgc")):
            raise RuntimeError("Windows PGO probe did not produce training counts")


if __name__ == "__main__":
    main()
