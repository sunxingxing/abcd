# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0

"""Build O1 counterparts of the checked-in class initialization modules."""
from hashlib import sha256
from pathlib import Path
import subprocess

compiler = Path('/Applications/DevEco-Studio.app/Contents/sdk/default/openharmony/ets/build-tools/ets-loader/bin/ark/build-mac/bin/es2abc')
if sha256(compiler.read_bytes()).hexdigest() != '4d921b123d050309231436be967860a2facb79cd2c241b5b37f3b08f74b54bca':
    raise RuntimeError('unexpected es2abc build')

directory = Path(__file__).resolve().parent
root = directory.parents[3]
fixtures = directory.relative_to(root)
for baseline in sorted(fixtures.glob('*.abc')):
    if baseline.stem.endswith('-O1'):
        continue
    name = baseline.stem
    record = 'class_self_' + name
    if name == 'self':
        record = 'class_self_initialization'
    elif name.startswith(('completed', 'member_')):
        record = name
    subprocess.run([compiler, '--module', '--merge-abc', '--opt-level=1',
                    '--record-name=' + record, '--output', fixtures / (name + '-O1.abc'),
                    baseline.with_suffix('.js')], cwd=root, check=True)
