#!/usr/bin/env python3
# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0

"""Check the script receiver and original global declaration placement."""

import argparse
import json
from pathlib import Path
import sys
import tempfile

sys.dont_write_bytecode = True
from script_construct_spread import COMPILER, observe, read_record, run


DIRECT = '''"use strict";
this.abcdOracleTrace = JSON.stringify([this === globalThis, typeof this]);
'''
SHADOWED = '''"use strict";
const outer = this;
{
  const globalThis = {};
  this.abcdOracleTrace = JSON.stringify([this === outer, this === globalThis]);
}
'''
BRANCH = '''"use strict";
let greeting = 0;
if (this.scriptSeed) {
  greeting = 7;
} else {
  greeting = 9;
}
const observed = this;
observed.abcdOracleTrace = JSON.stringify([greeting, observed === this]);
'''
NODE_SCRIPT = '''
import assert from 'node:assert/strict';
import fs from 'node:fs';
import vm from 'node:vm';
const [source, seed, recovered] = process.argv.slice(1);
const scope = vm.createContext({scriptSeed: seed === 'true'});
const completion = new vm.Script(fs.readFileSync(source, 'utf8')).runInContext(scope);
if (recovered === 'true') assert.equal(completion, undefined);
console.log(scope.abcdOracleTrace);
'''


def compile_input(source, abc, optimization, merged):
    packaging = ('--merge-abc', '--record-name=scriptReceiver') if merged else ()
    run(COMPILER, '--extension=js', '--target-api-version=24',
        f'--opt-level={optimization}', *packaging, f'--output={abc}', source)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('engine', type=Path)
    parser.add_argument('node')
    parser.add_argument('output', type=Path)
    parser.add_argument('--ark-oracle', type=Path)
    args = parser.parse_args()
    args.output.mkdir(parents=True, exist_ok=True)
    cases = (
        ('direct', DIRECT, [[True, 'object']] * 2),
        ('shadowed', SHADOWED, [[True, False]] * 2),
        ('branch', BRANCH, [[9, True], [7, True]]),
        ('branch-global', BRANCH.replace('this', 'globalThis'), [[9, True], [7, True]]),
    )
    with tempfile.TemporaryDirectory(dir=args.output) as scratch:
        for label, source, expected in cases:
            for optimization in (0, 1, 2):
                for merged in (False, True):
                    directory = Path(scratch) / f'{label}-O{optimization}-{merged}'
                    directory.mkdir()
                    original = directory / 'input.js'
                    original.write_text(source)
                    abc = directory / 'input.abc'
                    compile_input(original, abc, optimization, merged)
                    output = directory / 'export'
                    record = read_record(args.engine, abc, output)
                    assert record['source_complete'] and record['source_language'] == 'javascript-script', record
                    emitted = output / record['source']
                    assert emitted.suffix == '.js', emitted
                    for source_path in (original, emitted):
                        for seed, observation in zip(('false', 'true'), expected):
                            recovered = str(source_path == emitted).lower()
                            actual = json.loads(run(args.node, '--input-type=module', '-e',
                                                    NODE_SCRIPT, source_path, seed, recovered))
                            assert actual == observation, (source_path, seed, actual, observation)
                            if args.ark_oracle and not merged:
                                _, actual_ark = observe(args.node, args.ark_oracle, source_path, optimization,
                                                        f'this.scriptSeed = {seed};\n', '')
                                assert actual_ark == observation, (source_path, seed, actual_ark, observation)
                    print(f'{label} O{optimization} {"merged" if merged else "bundle"} {expected}')


if __name__ == '__main__':
    main()
