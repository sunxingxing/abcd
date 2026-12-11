#!/usr/bin/env python3
# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0

"""Real compiler evidence and exact resource boundaries, never production inputs."""
import pathlib
import subprocess
import sys
import tempfile

probe, compiler, directory = sys.argv[1:]
root = pathlib.Path(directory)
root.mkdir(parents=True, exist_ok=True)
# Separate invocations must not replace an ABC while another probe reads it.
root = pathlib.Path(tempfile.mkdtemp(prefix="run-", dir=root))
for count in (200, 201, 400, 800):
    source = root / f"self_{count}.js"
    abc = source.with_suffix(".abc")
    source.write_text("export class C {\n" + "\n".join(
        f"static x{i} = new C();" for i in range(count)) + "\n}\n")
    subprocess.run([compiler, "--module", "--merge-abc", "--opt-level=0",
                    f"--record-name=self_{count}", "--output", str(abc), str(source)], check=True)
    result = subprocess.run([probe, str(abc)], check=True, capture_output=True, text=True)
    print(count, result.stdout, end="", flush=True)
    source = root / f"outer_{count}.js"
    abc = source.with_suffix(".abc")
    source.write_text("let outer = 7;\nexport class C {\n" + "\n".join(
        f"static x{i} = C.read(outer);" for i in range(count)) +
        "\nstatic read(value) { return value; }\n}\n")
    subprocess.run([compiler, "--module", "--merge-abc", "--opt-level=0",
                    f"--record-name=outer_{count}", "--output", str(abc), str(source)], check=True)
    result = subprocess.run([probe, str(abc)], check=True, capture_output=True, text=True)
    print("outer", count, result.stdout, end="", flush=True)

    source = root / f"completed_{count}.js"
    abc = source.with_suffix(".abc")
    source.write_text("class C { static x = new C(); static getInstance() { return this.x; } }\n"
                      + "export const values = [" + ",".join(
                          "C.getInstance()" for _ in range(count)) + "];\n")
    subprocess.run([compiler, "--module", "--merge-abc", "--opt-level=0",
                    f"--record-name=completed_{count}", "--output", str(abc), str(source)], check=True)
    result = subprocess.run([probe, str(abc)], check=True, capture_output=True, text=True)
    print("completed", count, result.stdout, end="", flush=True)

    # Many member owners and a parent-linked forwarding chain. Each selected
    # view borrows one root seal and scans only its own graph/references.
    for shape in ("members", "nested_members"):
        source = root / f"{shape}_{count}.js"
        abc = source.with_suffix(".abc")
        if shape == "members":
            body = "\n".join(f"static m{i}() {{ return C; }}" for i in range(count))
            body += "\nstatic x = C.m0();"
        else:
            body = "static get() { " + "".join(f"function f{i}() {{ " for i in range(count))
            body += "return C; " + "".join(f"}} return f{i}(); " for i in reversed(range(count)))
            body += "}\nstatic x = C.get();"
        source.write_text("export class C {\n" + body + "\n}\n")
        subprocess.run([compiler, "--module", "--merge-abc", "--opt-level=0",
                        f"--record-name={shape}_{count}", "--output", str(abc), str(source)], check=True)
        result = subprocess.run([probe, str(abc)], check=True, capture_output=True, text=True)
        print(shape, count, result.stdout, end="", flush=True)
