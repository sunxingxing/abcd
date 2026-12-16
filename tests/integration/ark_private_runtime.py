#!/usr/bin/env python3
# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0

"""Run private-field ABC fixtures on the DevEco macOS previewer VM."""

import argparse
import hashlib
import json
from pathlib import Path
import subprocess
import sys


ROOT = Path(__file__).resolve().parents[2]
sys.dont_write_bytecode = True
sys.path.insert(0, str(ROOT))
from tools import artifacts

SDK = Path('/Applications/DevEco-Studio.app/Contents/sdk/default/openharmony')
FIXTURES = Path(__file__).parent / 'fixtures/private_field_runtime'
TRACE_PREFIX = 'ABCD-ARK-TRACE '
ARK_TRACE = {
    'keyCount': 1, 'symbolCount': 1, 'description': None, 'reflected': 1,
    'errors': ['TypeError'] * 3, 'presence': [True, True, False],
    'frozenWrite': None, 'after': 1,
}
NODE_TRACE = {
    **ARK_TRACE, 'keyCount': 0, 'symbolCount': 0, 'reflected': None,
    'presence': [True, False, False], 'after': 9,
}
QUEUE_TRACE = {
    'empty': [0, None, None], 'initial': [[None, None], [None, None], [None, 0]],
    'descriptors': [[True, True, True]] * 3,
    'methods': [['[Symbol.iterator]', 0, True, False, True], ['drain', 0, True, False, True]],
    'override': [None, [None, None, None]],
    'queued': [3, None, [None, 2, 3]],
    'drained': [{'done': False}, {'value': 'stopped', 'done': True}, 2, [2, 3]],
    'cleared': [1, {'value': 'stored'}, {'value': 'stored'}, 0],
}


def run(command, lock):
    result = subprocess.run(command, text=True, capture_output=True,
                            timeout=30, pass_fds=(lock.fileno(),))
    if result.returncode:
        raise RuntimeError(f'{command[0]} exited {result.returncode}\n{result.stdout}{result.stderr}')
    return result.stdout


def ark_trace(command, lock):
    rows = [line.removeprefix(TRACE_PREFIX) for line in run(command, lock).splitlines()
            if line.startswith(TRACE_PREFIX)]
    if len(rows) != 1:
        raise ValueError(f'expected one Ark trace, received {len(rows)}')
    return json.loads(rows[0])


def verify(label, actual, expected):
    if actual != expected:
        raise ValueError(f'{label}: expected {expected!r}, received {actual!r}')
    print(json.dumps({'case': label, 'trace': actual}, sort_keys=True), flush=True)


def digest(path):
    with path.open('rb') as data:
        return hashlib.file_digest(data, 'sha256').hexdigest()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--sdk', type=Path, default=SDK)
    parser.add_argument('--queue', type=Path, help='also run the Queue trace on this merged ABC')
    parser.add_argument('--record', help='record for the Queue trace')
    args = parser.parse_args()
    if bool(args.queue) != bool(args.record):
        parser.error("--queue and --record must be supplied together")

    _, shared, worktrees = artifacts.project_paths()
    build = shared / 'build'
    output = build / 'ark-private-runtime'
    with artifacts.lease(build) as lock:
        output.mkdir(exist_ok=True)
        try:
            sdk = args.sdk.resolve(strict=True)
            previewer = sdk / 'previewer'
            libs = previewer / 'common/bin'
            compiler = sdk / 'ets/build-tools/ets-loader/bin/ark/build-mac/bin/es2abc'
            runtime = ROOT / 'references/openharmony/arkcompiler/ets_runtime'
            core = ROOT / 'references/openharmony/arkcompiler/runtime_core'
            oracle = output / 'oracle'
            run(['clang++', '-std=c++20', '-Wno-c++11-narrowing', '-DNDEBUG', '-DPANDA_TARGET_MACOS',
                 '-DUSE_CMS_GC=0', '-DUSE_STICKY_CMS_GC=0', '-I', runtime,
                 '-I', core / 'libpandabase/include', '-I', core / 'common_interfaces',
                 ROOT / 'tests/support/ark_previewer_oracle.cc', '-L', libs, '-lark_jsruntime',
                 f'-Wl,-rpath,{libs}', '-o', oracle], lock)
            version = json.loads((previewer / 'oh-uni-package.json').read_text())['version']
            print(json.dumps({'previewer': version, 'runtime_sha256': digest(libs / 'libark_jsruntime.dylib'),
                              'es2abc_sha256': digest(compiler)}, sort_keys=True), flush=True)

            def compile_script(script, output_name, level):
                abc = output / f'{output_name}.abc'
                run([compiler, '--extension=js', '--target-api-version=24', f'--opt-level={level}',
                     '--output', abc, script], lock)
                return abc

            original = FIXTURES / 'field.js'
            original_text = original.read_text()
            renamed = output / 'field-renamed.js'
            renamed.write_text(original_text.replace('#value', '#field0'))
            for label, script in (('field', original), ('field-renamed', renamed)):
                for level in (0, 1, 2):
                    case = f'{label}-O{level}'
                    abc = compile_script(script, case, level)
                    verify(case, ark_trace([oracle, abc], lock), ARK_TRACE)
            node_script = original_text + '\nconsole.log(globalThis.abcdOracleTrace);\n'
            verify('node', json.loads(run(['node', '-e', node_script], lock)), NODE_TRACE)
            if args.queue:
                fixture = compile_script(FIXTURES / 'queue.js', 'queue', 0)
                command = [oracle, fixture, args.queue.resolve(strict=True), args.record]
                verify('queue', ark_trace(command, lock), QUEUE_TRACE)
        finally:
            artifacts.trim(build, artifacts.LIMITS['build'], newest=output, worktrees=worktrees)


if __name__ == '__main__':
    main()
