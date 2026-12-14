#!/usr/bin/env python3
# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0

"""Compare ordering checks and retained forest size across self-built accessor families."""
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
            measurements = {key: int(value) for key, value in
                            re.findall(r"\b(retained_nodes|order_checks)=(\d+)", result.stdout)}
            assert measurements and all(measurements.values()), result.stdout
            if previous is not None:
                assert measurements.keys() == previous.keys(), (previous, measurements)
                for key, value in measurements.items():
                    if key == "order_checks":
                        assert value == previous[key], (key, previous, measurements)
                    else:
                        assert value < previous[key] * 3, (key, previous, measurements)
            previous = measurements


if __name__ == "__main__":
    main()
