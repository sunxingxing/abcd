#!/usr/bin/env python3
# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0

"""Native object-accessor syntax only; no ABC equivalence claim."""
import subprocess
import sys
import tempfile
from pathlib import Path

with tempfile.TemporaryDirectory() as directory:
    source = Path(directory) / 'accessors.mjs'
    subprocess.run([sys.argv[1], source], check=True)
    subprocess.run(['node', '--check', source], check=True)
    subprocess.run(['node', Path(__file__).resolve().parents[1] / 'integration/object_accessor_syntax.mjs', source], check=True)
