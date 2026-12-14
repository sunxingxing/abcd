#!/usr/bin/env python3
# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0

"""Exercise the loader-owned callable with independently constructed ABCs."""

import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import unittest

from isa_paths import build_dir, tool

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'support/abc'))
from builder import FunctionCode, Instruction, Label, Module, Profile, build

BUILD = build_dir()
NODE = os.environ.get('ABCD_TEST_NODE', 'node')
CATALOG = BUILD / 'generated/abcd/abc/generated_isa.h'
OPCODES = {name: int(code) for name, code in re.findall(
    r'\bk(\w+)\s*=\s*(\d+)', CATALOG.read_text())}


def op(name, *operands):
    return Instruction(OPCODES[name], bytes(operands))


def observe_entry(copied, profile, script=False, colliding_global=False):
    # The hidden function entry occupies the first invocation slot after locals.
    locals_count = 3
    resume = Label(0)
    if copied:
        read = (op('MOV_V8_V8', 2, locals_count),
                Instruction(OPCODES['JMP_IMM8'], target=resume, delta_width=1),
                resume, op('LDA_V8', 2), op('STA_V8', 1))
        argument = 1
    else:
        read = (op('LDFUNCTION'), op('STA_V8', 0))
        argument = 0
    callee = 'moduleEntry0' if colliding_global else 'observe'
    call = (op('TRYLDGLOBALBYNAME_IMM8_ID16', 0, 1, 0),
            op('CALLARG1_IMM8_V8', 1, argument))
    code = read + call
    if not script:
        code += (op('STMODULEVAR_IMM8', 0),) + call + (op('STMODULEVAR_IMM8', 1),)
    return Module(code + (op('RETURNUNDEFINED'),), registers=locals_count,
                  exports=() if script else ('first', 'second'), pool_strings=(callee,),
                  profile=profile, script=script)


def nested_callable():
    function = FunctionCode('recur', (op('LDFUNCTION'), op('RETURN')), registers=0)
    return Module((op('DEFINEFUNC_IMM8_ID16_IMM8', 0, 1, 0, 0),
                   op('STMODULEVAR_IMM8', 0), op('RETURNUNDEFINED')),
                  functions=(function,), exports=('recur',))

def initializer_write_in_callback():
    # The observer can run the callback before the entry initializes the slot.
    callback = FunctionCode('writeValue', (
        op('LDAI_IMM32', 1, 0, 0, 0), op('STMODULEVAR_IMM8', 0), op('RETURNUNDEFINED')))
    observe = (op('TRYLDGLOBALBYNAME_IMM8_ID16', 0, 2, 0), op('CALLARG1_IMM8_V8', 1, 0))
    entry = (op('LDFUNCTION'), op('STA_V8', 0)) + observe + (
        op('DEFINEFUNC_IMM8_ID16_IMM8', 0, 1, 0, 0), op('STA_V8', 0)) + observe + (
        op('LDAI_IMM32', 2, 0, 0, 0), op('STMODULEVAR_IMM8', 0), op('RETURNUNDEFINED'))
    return Module(entry, pool_strings=('observe',), functions=(callback,), exports=('value',))


class ModuleEntryInput(unittest.TestCase):
    def export(self, directory, fixture, label):
        abc = directory / f'{label}.abc'
        abc.write_bytes(build(fixture)[0])
        output = directory / label
        run = subprocess.run([tool(BUILD, 'abcd'), 'd', abc, '-o', output,
                              '--workers', '8', '--debug-artifacts', '--require-complete'],
                             capture_output=True, text=True,
                             env={**os.environ, 'ABCD_CACHE_DIR': 'off'})
        record, = json.loads((output / 'manifest.json').read_text())['records']
        return run, record, output

    def test_loader_identity_and_order(self):
        oracle = '''
import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
import vm from 'node:vm';
const [path, binding, callee] = process.argv.slice(1);
const entry = () => { throw Error('the initializer should never be re-invoked'); };
const exceptional = Error('observed failure');
async function run(identity, fail) {
  const reached = [];
  const context = vm.createContext({[callee](value) {
    reached.push(value);
    if (fail && reached.length === 2) throw exceptional;
    return reached.length;
  }});
  if (identity) Object.defineProperty(context, binding, {value: identity});
  const module = new vm.SourceTextModule(readFileSync(path, 'utf8'), {context});
  await module.link(() => assert.fail('unexpected import'));
  if (!identity) {
    await assert.rejects(module.evaluate(), {name: 'ReferenceError'});
    assert.deepEqual(reached, []);
  } else if (fail) {
    await assert.rejects(module.evaluate(), error => error === exceptional);
    assert.equal(module.namespace.first, 1);
    assert.deepEqual(reached, [entry, entry]);
  } else {
    await module.evaluate();
    assert.deepEqual([module.namespace.first, module.namespace.second], [1, 2]);
    assert.deepEqual(reached, [entry, entry]);
  }
}
await run(entry, false);
await run(entry, true);
await run(undefined, false);
'''
        with tempfile.TemporaryDirectory(dir=BUILD) as temporary:
            directory = Path(temporary)
            for copied, profile, collision in (
                (False, Profile.DYNAMIC1206, False),
                (True, Profile.DYNAMIC2400, False),
                (True, Profile.DYNAMIC1206, True),
            ):
                with self.subTest(copied=copied, profile=profile, collision=collision):
                    run, record, output = self.export(
                        directory, observe_entry(copied, profile, colliding_global=collision),
                        f'entry-{profile.name}-{copied}-{collision}')
                    self.assertEqual(run.returncode, 3, run.stderr)
                    self.assertEqual(record['source_status'], 4, record)
                    binding = record['host_module_entry_binding']
                    callee = 'moduleEntry0' if collision else 'observe'
                    self.assertNotEqual(binding, callee)
                    source = output / record['incomplete_source']
                    self.assertIn('INCOMPLETE', source.read_text())
                    node = subprocess.run([NODE, '--experimental-vm-modules',
                                           '--input-type=module', '-e', oracle,
                                           source, binding, callee],
                                          capture_output=True, text=True)
                    self.assertEqual(node.returncode, 0, node.stderr)

    def test_only_module_roots_get_external_input(self):
        with tempfile.TemporaryDirectory(dir=BUILD) as temporary:
            directory = Path(temporary)
            run, record, output = self.export(directory, nested_callable(), 'nested')
            self.assertEqual(run.returncode, 0, (run.stderr, record))
            self.assertEqual(record['source_status'], 0, record)
            self.assertNotIn('host_module_entry_binding', record)
            node = subprocess.run([NODE, '--input-type=module', '-e',
                                   'const {recur} = await import(process.argv[1]); '
                                   'if (recur() !== recur) throw Error("lost self identity");',
                                   (output / record['source']).as_uri()], capture_output=True, text=True)
            self.assertEqual(node.returncode, 0, node.stderr)
            run, record, _ = self.export(
                directory, observe_entry(False, Profile.DYNAMIC1206, script=True), 'script')
            self.assertEqual(run.returncode, 3, run.stderr)
            self.assertEqual(record['source_status'], 3, record)
            self.assertNotIn('host_module_entry_binding', record)

    def test_unused_entry_value_has_no_external_input(self):
        module = Module((op('LDFUNCTION'), op('RETURNUNDEFINED')))
        with tempfile.TemporaryDirectory(dir=BUILD) as temporary:
            run, record, _ = self.export(Path(temporary), module, 'unused')
            self.assertEqual(run.returncode, 0, (run.stderr, record))
            self.assertEqual(record['source_status'], 0, record)
            self.assertNotIn('host_module_entry_binding', record)

    def test_opaque_callback_cannot_assume_module_slot_initialized(self):
        with tempfile.TemporaryDirectory(dir=BUILD) as temporary:
            run, record, _ = self.export(
                Path(temporary), initializer_write_in_callback(), 'early-callback')
            self.assertEqual(run.returncode, 3, run.stderr)
            self.assertEqual(record['source_status'], 3, record)
            self.assertIn({'domain': 'abcd::source::ModuleAliasError', 'value': 5},
                          record['source_failure']['causes'])


if __name__ == '__main__':
    unittest.main()
