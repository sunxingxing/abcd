# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0

"""Resolve the binaries and generated files from the same ISA test build."""

import os
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]


def build_dir(root=ROOT):
    return Path(os.environ.get("ABCD_ISA_BUILD", root / "artifacts/build/regression")).resolve()


def tool(build, name):
    # Multi-config CMake generators place binaries below the build root.
    directory = Path(os.environ.get("ABCD_ISA_BIN", build)) if build == build_dir() else build
    return directory / (name + ".exe" if os.name == "nt" else name)
