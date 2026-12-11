#!/usr/bin/env python3
# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0

"""Compile independent accessor families and measure bounded context construction."""
import pathlib
import re
import subprocess
import sys
import tempfile


def main():
    executable, compiler = map(pathlib.Path, sys.argv[1:])
    previous = None
    with tempfile.TemporaryDirectory(prefix="object-contexts-") as directory:
        root = pathlib.Path(directory)
        for count in (200, 201, 400, 800):
            source = root / "source.js"
            output = root / "source.abc"
            source.write_text("export function scale() { return {\n" + ",\n".join(
                f"get p{i}() {{ return {i}; }}, set p{i}(v) {{}}"
                for i in range(count)) + "\n}; }\n")
            subprocess.run([str(compiler), "--module", "--merge-abc", "--extension=js",
                            "--record-name=context_scale", "--source-file=source.js",
                            f"--output={output}", str(source)], check=True,
                           capture_output=True, text=True)
            result = subprocess.run([str(executable), str(output), str(count)],
                                    check=False, capture_output=True, text=True)
            assert result.returncode == 0, (result.stdout, result.stderr)
            print(result.stdout, end="", flush=True)
            work = {key: int(value) for key, value in
                    re.findall(r"\b(\w*work)=(\d+)", result.stdout)}
            assert "work" in work, result.stdout
            if previous is not None:
                assert work.keys() == previous.keys(), (previous, work)
                for key, value in work.items():
                    assert value < previous[key] * 3, (key, previous, work)
            previous = work


if __name__ == "__main__":
    main()
