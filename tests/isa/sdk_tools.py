# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0
"""Resolve executable dependencies without changing recorded fixture hashes."""
import os
from pathlib import Path
import sys
import unittest

MAC_SDK = Path('/Applications/DevEco-Studio.app/Contents/sdk/default/openharmony')
MAC_COMPILER = MAC_SDK / 'ets/build-tools/ets-loader/bin/ark/build-mac/bin/es2abc'
MAC_DISASM = MAC_SDK / 'toolchains/ark_disasm'


def pinned(name, fallback):
    # Explicitly supplied evidence must exist and pass the fixture's own hash check.
    if os.getenv(name):
        path = Path(os.environ[name])
        if not path.is_file():
            raise FileNotFoundError(path)
        return path
    return fallback


COMPILER = Path(os.getenv('ABCD_ES2ABC') or MAC_COMPILER)
DISASM = Path(os.getenv('ABCD_SDK_DISASM') or MAC_DISASM)
PINNED_COMPILER = pinned('ABCD_PINNED_ES2ABC', Path(os.getenv('ABCD_SDK_COMPILER') or MAC_COMPILER)
                         if sys.platform == 'darwin' else MAC_COMPILER)
PINNED_DISASM = pinned('ABCD_PINNED_DISASM', DISASM if sys.platform == 'darwin' else MAC_DISASM)


def requires(*tools):
    missing = [str(path) for path in tools if not path.is_file()]
    return unittest.skipIf(bool(missing), 'Missing SDK tool: ' + ', '.join(missing))


def compile_command(compiler, recorded, output):
    """Replay fixture options with a local executable and an isolated output."""
    args = recorded[1:]
    if sum(arg.startswith('--output=') for arg in args) != 1:
        raise ValueError('Expected one output in the recorded compiler command')
    return [str(compiler), *(f'--output={output}' if arg.startswith('--output=') else arg
                             for arg in args)]


def main(**kwargs):
    # Run independent methods too. A failure always wins over any SDK skips.
    result = unittest.main(exit=False, **kwargs).result
    if not result.wasSuccessful():
        raise SystemExit(1)
    for _, reason in result.skipped:
        if reason.startswith('Missing SDK tool:'):
            print(reason, file=sys.stderr)
            raise SystemExit(77)
