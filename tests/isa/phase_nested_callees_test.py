#!/usr/bin/env python3
# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0

"""Recover a selected operand of an inner plain call under a saved Reference."""
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[2]
HARNESS = ROOT / 'tests/integration/phase_nested_callees.mjs'
COMPILER = Path('/Applications/DevEco-Studio.app/Contents/sdk/default/openharmony/'
                'ets/build-tools/ets-loader/bin/ark/build-mac/bin/es2abc')
STRUCTURE = Path(sys.argv.pop(1))


def recover(directory, program, level, api):
    source = directory / 'original.mjs'
    abc = directory / 'entry.abc'
    out = directory / 'out'
    source.write_text(program)
    subprocess.run([COMPILER, '--module', '--merge-abc', '--extension=js',
                    f'--target-api-version={api}', f'--opt-level={level}',
                    f'--output={abc}', source], check=True, capture_output=True)
    subprocess.run([STRUCTURE, abc, out, '--value-source', '--debug-artifacts', '--workers', '8'],
                   check=True, capture_output=True)
    records = json.loads((out / 'manifest.json').read_text())['records']
    return source, out, next(record for record in records if record['source_status'] != 2)


class PhaseNestedCallees(unittest.TestCase):
    @unittest.skipUnless(COMPILER.is_file(), 'DevEco compiler required')
    def test_saved_sibling_references(self):
        cases = (
            ('p.produce(p.key())', 'p.out(p.first(), EARLY, p.end(p.flag ? p.yes() : p.no()))', ''),
            ('q[p.key(p.arg)]', 'p.out(EARLY, p.last(p.x === (p.flag || (p.observe, p.test()) ? '
             '(p.observe, p.yes()) : p.no())))', ''),
            ('q[p.key(p.arg)]', 'p.out(EARLY, p.end(p.flag ? p.yes() : p.no()))', 'p.before();'),
        )
        for value, outer, before in cases:
            earlier = (f'p.left(p.guard(v = {value}, null) || (p.observe, v === undefined) ? '
                       '(p.observe, undefined) : v[p.pick()](), null)')
            expression = outer.replace('EARLY', earlier)
            for level in (0, 2):
                with self.subTest(value=value, outer=outer, level=level), tempfile.TemporaryDirectory() as temporary:
                    program = f'''export function run(p, q) {{
                        let v;
                        try {{ {before} return {expression}; }}
                        catch (error) {{ return p.fail(error); }}
                    }}
                    '''
                    source, out, record = recover(Path(temporary), program, level, 24)
                    self.assertEqual(record['source_status'], 0, record.get('source_failure'))
                    subprocess.run(['node', HARNESS, source, out / record['source'], 'saved_siblings'], check=True)

    @unittest.skipUnless(COMPILER.is_file(), 'DevEco compiler required')
    def test_selected_argument(self):
        for callee in ('parameter', 'module', 'saved_getter', 'closure', 'late_plain', 'late_member'):
            for level in (0, 2):
                with self.subTest(callee=callee, level=level), tempfile.TemporaryDirectory() as temporary:
                    binding = 'import { convert } from "./dependency.mjs";\n' if callee == 'module' else ''
                    arguments = 'base, input, lookup, unit' if binding else 'base, input, lookup, unit, convert'
                    setup = {'saved_getter': 'const cached = lookup.converter;',
                             'closure': 'const cached = v => convert(v);'}.get(callee, '')
                    call = 'base.method(convert(lookup.read(input, "a") ?? "") / unit.scale)'
                    if setup or callee.startswith('late_'):
                        inner = {'late_plain': '(0, lookup.converter)', 'late_member': 'lookup.converter'}.get(callee, 'cached')
                        call = (f'base.method({{value: unit.choose ? {inner}(lookup.read(input, "a") ?? "") '
                                '/ unit.scale : "skipped"})')
                    program = binding + f'''export function run({arguments}) {{
                        try {{
                            {setup}
                            const out = {{}};
                            out.value = {call};
                            return out;
                        }} catch (error) {{ return error; }}
                    }}
                    '''
                    source, out, record = recover(Path(temporary), program, level, 18)
                    if callee == 'late_plain' and record['source_status'] != 0:
                        # This form still needs a proof for an effectful plain callee
                        # inside the member-call interval. Check its exact refusal.
                        self.assertEqual(record['source_status'], 3)
                        self.assertEqual(record['source_failure']['call_reference']['kind'], 1)
                        continue
                    self.assertEqual(record['source_status'], 0, record.get('source_failure'))
                    subprocess.run(['node', HARNESS, source, out / record['source'], callee], check=True)


if __name__ == '__main__':
    unittest.main()
