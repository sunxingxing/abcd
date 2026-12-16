#!/usr/bin/env python3
# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0

"""Compare original and optimized class initialization proofs at increasing sizes."""
import pathlib
import subprocess
import sys
import tempfile

probe, compiler, directory = sys.argv[1:]
root = pathlib.Path(directory)
root.mkdir(parents=True, exist_ok=True)


def check(source):
    for level in (0, 1):
        abc = source.with_suffix(f".O{level}.abc")
        subprocess.run([compiler, "--module", "--merge-abc", f"--opt-level={level}",
                        f"--record-name={source.stem}", "--output", str(abc), str(source)], check=True)
        result = subprocess.run([probe, str(abc)], check=True, stdout=subprocess.PIPE, text=True)
        print(source.stem, f"O{level}", result.stdout, end="", flush=True)


def exercise(root, count):
    source = root / f"self_{count}.js"
    source.write_text("export class C {\n" + "\n".join(
        f"static x{i} = new C();" for i in range(count)) + "\n}\n")
    check(source)
    source = root / f"outer_{count}.js"
    source.write_text("let outer = 7;\nexport class C {\n" + "\n".join(
        f"static x{i} = C.read(outer);" for i in range(count)) +
        "\nstatic read(value) { return value; }\n}\n")
    check(source)

    source = root / f"completed_{count}.js"
    source.write_text("class C { static x = new C(); static getInstance() { return this.x; } }\n"
                      + "export const values = [" + ",".join(
                          "C.getInstance()" for _ in range(count)) + "];\n")
    check(source)

    # Many member owners and a parent-linked forwarding chain. Each selected
    # view borrows one root seal and scans only its own graph/references.
    for shape in ("members", "nested_members"):
        source = root / f"{shape}_{count}.js"
        if shape == "members":
            body = "\n".join(f"static m{i}() {{ return C; }}" for i in range(count))
            body += "\nstatic x = C.m0();"
        else:
            body = "static get() { " + "".join(f"function f{i}() {{ " for i in range(count))
            body += "return C; " + "".join(f"}} return f{i}(); " for i in reversed(range(count)))
            body += "}\nstatic x = C.get();"
        source.write_text("export class C {\n" + body + "\n}\n")
        check(source)


with tempfile.TemporaryDirectory(prefix="run-", dir=root) as scratch:
    for size in (200, 201, 400, 800):
        exercise(pathlib.Path(scratch), size)
