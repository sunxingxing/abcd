#!/usr/bin/env python3
# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0

"""Exercise the loader-owned callable with independently constructed ABCs."""

from dataclasses import replace
from itertools import product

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
from builder import Catch, FunctionCode, Instruction, Label, Module, Profile, build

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

    def test_callable_return_and_reentry(self):
        oracle = """
import assert from 'node:assert/strict';
let entry, count = 0, effects = 0;
globalThis.observe = fn => {
  if (entry) assert.equal(fn, entry);
  entry = fn;
  return ++count !== 2;
};
globalThis.effect = () => ++effects;
await import(process.argv[1]);
assert.equal(effects, 0);
assert.equal(entry(), undefined);
assert.equal(effects, 1);
assert.equal(entry(), entry);
assert.equal(effects, 1);
const failure = Error('stop');
globalThis.observe = () => { throw failure; };
assert.throws(entry, error => error === failure);
assert.equal(effects, 1);
"""
        with tempfile.TemporaryDirectory(dir=BUILD) as temporary:
            for copied in (False, True):
                later = Label(0)
                read = ((op('MOV_V8_V8', 0, 1),) if copied else
                        (op('LDFUNCTION'), op('STA_V8', 0)))
                fixture = Module(read + (
                    op('TRYLDGLOBALBYNAME_IMM8_ID16', 0, 1, 0),
                    op('CALLARG1_IMM8_V8', 1, 0),
                    Instruction(OPCODES['JEQZ_IMM8'], target=later, delta_width=1),
                    op('LDA_V8', 0), op('RETURN'), later,
                    op('TRYLDGLOBALBYNAME_IMM8_ID16', 3, 2, 0),
                    op('CALLARG0_IMM8', 4), op('RETURNUNDEFINED')),
                    pool_strings=('observe', 'effect'),
                    profile=Profile.DYNAMIC2400 if copied else Profile.DYNAMIC1206)
                run, record, output = self.export(Path(temporary), fixture, f'reentry-{copied}')
                self.assertEqual(run.returncode, 0, (run.stderr, record))
                self.assertEqual(record['source_status'], 0)
                self.assertNotIn('host_module_entry_binding', record)
                node = subprocess.run([NODE, '--input-type=module', '-e', oracle,
                                       (output / record['source']).as_uri()], capture_output=True, text=True)
                self.assertEqual(node.returncode, 0, node.stderr)

    def test_saved_receiver(self):
        with tempfile.TemporaryDirectory(dir=BUILD) as temporary:
            directory = Path(temporary)
            for copied in (False, True):
                load = (op('LDEXTERNALMODULEVAR_IMM8', 0), op('STA_V8', 0))
                get = (op('LDOBJBYNAME_IMM8_ID16', 0, 1, 0), op('STA_V8', 1))
                expose = (op('TRYLDGLOBALBYNAME_IMM8_ID16', 2, 2, 0),
                          op('CALLARG1_IMM8_V8', 3, 1), op('STA_V8', 2))
                save = (op('MOV_V8_V8', 3, 1),) if copied else ()
                invoke = (op('LDA_V8', 3 if copied else 1), op('CALLTHIS1_IMM8_V8_V8', 4, 0, 2),
                          op('STMODULEVAR_IMM8', 0), op('RETURNUNDEFINED'))
                fixture = Module(load + get + save + expose + invoke, registers=4,
                                 pool_strings=('method', 'argument'), imports=(('./dep.mjs', 'obj'),),
                                 exports=('result',))
                run, record, output = self.export(directory, fixture, f'saved-{copied}')
                self.assertEqual(record['source_status'], 5, (run.stderr, record))
                source = (output / record['approximate_source']).read_text()
                self.assertIn('Reflect.apply', source)
                self.assertEqual(run.returncode, 3)
                (directory / 'dep.mjs').write_text('export const obj = globalThis.receiver;')
                model = directory / 'saved.mjs'
                model.write_text(source)
                oracle = """
import assert from 'node:assert/strict';
const log = [];
function saved(n) { assert.equal(this, receiver); log.push('call'); return n + 1; }
globalThis.receiver = {get method() { log.push('get'); return saved; }};
globalThis.argument = fn => {
  assert.equal(fn, saved);
  log.push('arg');
  Object.defineProperty(receiver, 'method', {value: null});
  return 3;
};
assert.equal((await import(process.argv[1])).result, 4);
assert.deepEqual(log, ['get', 'arg', 'call']);
"""
                node = subprocess.run([NODE, '--input-type=module', '-e', oracle, model.as_uri()],
                                      capture_output=True, text=True)
                self.assertEqual(node.returncode, 0, node.stderr)
                # The saved reference independently justifies the receiver
                # retry. A guarded import cannot make Reflect.apply exact.
                guard = Instruction(OPCODES['THROW_UNDEFINEDIFHOLEWITHNAME_PREF_ID16'],
                                    bytes((3, 0)), opcode_width=2)
                guarded = Module((load[0], guard, load[1]) + get + save + expose + invoke,
                                 registers=4, pool_strings=('method', 'argument', 'obj'),
                                 imports=fixture.imports, exports=fixture.exports)
                run, guarded_record, output = self.export(directory, guarded, f'guarded-{copied}')
                self.assertEqual(run.returncode, 3)
                self.assertEqual(guarded_record['source_status'], 5, guarded_record)
                source = (output / guarded_record['approximate_source']).read_text()
                self.assertIn('Reflect.apply', source)
                model.write_text(source)
                node = subprocess.run([NODE, '--input-type=module', '-e', oracle, model.as_uri()],
                                      capture_output=True, text=True)
                self.assertEqual(node.returncode, 0, (source, node.stderr))

    def test_shared_import(self):
        start, end, handler, done = map(Label, range(4))
        direct = op('LDEXTERNALMODULEVAR_IMM8', 0)
        wide = Instruction(OPCODES['WIDE_LDEXTERNALMODULEVAR_PREF_IMM16'], bytes((0, 0)), opcode_width=2)
        guard = Instruction(OPCODES['THROW_UNDEFINEDIFHOLEWITHNAME_PREF_ID16'], bytes((1, 0)), opcode_width=2)
        read = op('LDOBJBYINDEX_IMM8_IMM16', 0, 0, 0)
        with tempfile.TemporaryDirectory(dir=BUILD) as temporary:
            for phased in (False, True):
                for name, load in [('direct', (direct,)), ('copy', (wide, op('STA_V8', 0), op('LDA_V8', 0))),
                                   ('guarded', (direct, guard))]:
                    with self.subTest(phased=phased, name=name):
                        code = load + (read, op('RETURNUNDEFINED'))
                        if phased:
                            code = (start,) + code + (end, handler, op('RETURNUNDEFINED'), done)
                        fixture = Module(code, pool_strings=('items',), shared=True, imports=(('./dep.mjs', 'items'),),
                                         catches=(Catch(start, end, handler, done),) if phased else ())
                        run, record, output = self.export(Path(temporary), fixture, f'{name}-{phased}')
                        exact = name == 'guarded'
                        self.assertEqual(record['source_status'], 0 if exact else 5, record)
                        self.assertEqual(run.returncode, 0 if exact else 3)
                        source = (output / record['source' if exact else 'approximate_source']).read_text()
                        self.assertIn('"use shared";', source)
                        self.assertIn('items[0]', source)
                        self.assertEqual('APPROXIMATE' in source, not exact)
                        self.assertEqual('catch' in source, phased)
                        # Exercise ordinary ESM GetValue and catch placement.
                        # Node does not implement Ark shared storage.
                        model = Path(temporary) / 'read.mjs'
                        model.write_text(source)
                        (model.parent / 'dep.mjs').write_text(
                            'export const items = {get 0() { ++globalThis.hits; throw globalThis.marker; }};')
                        oracle = """
import assert from 'node:assert/strict';
globalThis.hits = 0;
globalThis.marker = new Error('read');
const evaluation = import(process.argv[1]);
if (process.argv[2] === 'True') await evaluation;
else await assert.rejects(evaluation, error => error === globalThis.marker);
assert.equal(hits, 1);
"""
                        node = subprocess.run([NODE, '--input-type=module', '-e', oracle, model.as_uri(), str(phased)],
                                              capture_output=True, text=True)
                        self.assertEqual(node.returncode, 0, (source, node.stderr))

    def test_shared_import_other_domains(self):
        with tempfile.TemporaryDirectory(dir=BUILD) as temporary:
            for opcode in ('CALLRUNTIME_LDSENDABLEEXTERNALMODULEVAR_PREF_IMM8',
                           'CALLRUNTIME_LDLAZYMODULEVAR_PREF_IMM8'):
                load = Instruction(OPCODES[opcode], bytes((0,)), opcode_width=2)
                fixture = Module((load, op('LDOBJBYINDEX_IMM8_IMM16', 0, 0, 0), op('RETURNUNDEFINED')),
                                 shared=True, imports=(('./dep.mjs', 'items'),))
                _, record, _ = self.export(Path(temporary), fixture, opcode)
                self.assertEqual(record['source_status'], 3, record)

    def test_phased_callback_store(self):
        with tempfile.TemporaryDirectory(dir=BUILD) as temporary:
            base = initializer_write_in_callback()
            start, end, handler, done = map(Label, range(4))
            for shared, mode in product((False, True), ('direct', 'copy', 'absent')):
                entry = base.instructions[:4]
                if mode == 'copy':
                    entry = (op('MOV_V8_V8', 0, 1),) + entry[2:]
                elif mode == 'absent':
                    entry = ()
                code = entry + (start,) + base.instructions[4:-3] + (
                    end, op('RETURNUNDEFINED'), handler, op('RETURNUNDEFINED'), done)
                fixture = Module(code, functions=base.functions, pool_strings=base.pool_strings,
                                 exports=base.exports, shared=shared, catches=(Catch(start, end, handler, done),))
                run, record, output = self.export(Path(temporary), fixture, f'{mode}-{shared}')
                if mode == 'absent':
                    self.assertEqual(run.returncode, 3, record)
                    self.assertIn({'domain': 'abcd::source::ModuleAliasError', 'value': 5},
                                  record['source_failure']['causes'])
                    continue
                self.assertEqual(run.returncode, 0, (run.stderr, record))
                source = (output / record['source']).read_text()
                self.assertEqual(source.count('declare var value: unknown;'), 1)
                self.assertEqual(source.count('value = 1;'), 1)
                self.assertIn('catch', source)
                self.assertEqual('"use shared";' in source, shared)
                if shared:
                    # Adding an eager read must only change the read policy.
                    read = (op('LDEXTERNALMODULEVAR_IMM8', 0), op('LDOBJBYINDEX_IMM8_IMM16', 0, 0, 0))
                    combined = replace(fixture, instructions=read + code, imports=(('./dep.mjs', 'items'),))
                    _, saved, folder = self.export(Path(temporary), combined, f'combined-{mode}')
                    self.assertEqual(saved['source_status'], 5, saved)
                    text = (folder / saved['approximate_source']).read_text()
                    self.assertIn('declare var value: unknown;', text)
                    self.assertIn('APPROXIMATE', text)
                model = Path(temporary) / 'callback.mjs'
                model.write_text(source.replace('declare var ', 'var ').replace(': unknown;', ';'))
                oracle = '''
import assert from 'node:assert/strict';
const observed = [];
globalThis.observe = fn => {
  observed.push(fn);
  if (observed.length === 2) { fn(); throw Error('after write'); }
};
const mod = await import(process.argv[1]);
assert.equal(observed.length, 2);
assert.notEqual(observed[0], observed[1]);
assert.equal(mod.value, 1);
'''
                node = subprocess.run([NODE, '--input-type=module', '-e', oracle, model.as_uri()],
                                      capture_output=True, text=True)
                self.assertEqual(node.returncode, 0, (source, node.stderr))

    def test_child_only_store(self):
        with tempfile.TemporaryDirectory(dir=BUILD) as temporary:
            for copied in (False, True):
                base = initializer_write_in_callback()
                entry = base.instructions[:-3] + (op('RETURNUNDEFINED'),)
                if copied:
                    resume = Label(0)
                    entry = (op('MOV_V8_V8', 0, 1),
                             Instruction(OPCODES['JMP_IMM8'], target=resume, delta_width=1),
                             resume) + entry[2:]
                fixture = Module(entry, functions=base.functions, pool_strings=base.pool_strings,
                                 exports=base.exports)
                run, record, output = self.export(Path(temporary), fixture, f'child-{copied}')
                self.assertEqual(run.returncode, 0, (run.stderr, record))
                self.assertEqual(record['source_status'], 0)
                source = (output / record['source']).read_text()
                self.assertIn('declare var value: unknown;', source)
                self.assertEqual(source.count('value = '), 1)
                self.assertIn('value = 1;', source)
                self.assertNotIn('host_module_entry_binding', record)

    def test_callback_before_and_after_entry_store(self):
        # Node models the write-only Ark sink with a local binding. Only
        # the private read barrier and write ordering are exercised here.
        oracle = """
import assert from 'node:assert/strict';
let read, write, entry;
globalThis.observe = fn => {
  if (!entry) { entry = fn; return; }
  if (!read) {
    read = fn;
    assert.throws(read, ReferenceError);
    return;
  }
  write = fn;
  write();
  assert.equal(read(), 1);
};
const mod = await import(process.argv[1]);
assert.equal(mod.value, 2);
assert.equal(read(), 2);
write();
assert.equal(mod.value, 1);
assert.equal(read(), 1);
"""
        with tempfile.TemporaryDirectory(dir=BUILD) as temporary:
            directory = Path(temporary)
            base = initializer_write_in_callback()
            reader = FunctionCode('readValue', (
                op('LDLOCALMODULEVAR_IMM8', 0),
                Instruction(OPCODES['THROW_UNDEFINEDIFHOLEWITHNAME_PREF_ID16'], bytes((4, 0)), opcode_width=2), op('RETURN')))
            observe = (op('TRYLDGLOBALBYNAME_IMM8_ID16', 0, 3, 0), op('CALLARG1_IMM8_V8', 1, 0))
            entry = base.instructions[:2] + observe
            for index in (2, 1):
                entry += (op('DEFINEFUNC_IMM8_ID16_IMM8', 0, index, 0, 0),
                          op('STA_V8', 0)) + observe
            fixture = Module(entry + base.instructions[-3:], functions=base.functions + (reader,),
                             pool_strings=('observe', 'value'), exports=('value',))
            # Mirroring a shared variable would make a pair of writes observable.
            _, rejected, _ = self.export(directory, replace(fixture, shared=True), 'shared-read-write')
            self.assertEqual(rejected['source_status'], 3, rejected)
            self.assertEqual(rejected['source_failure_domain'], 'record_program', rejected)
            run, record, output = self.export(directory, fixture, 'read-write')
            self.assertEqual(run.returncode, 0, (run.stderr, record))
            source = (output / record['source']).read_text()
            self.assertEqual(source.count('declare var '), 1)
            model = directory / 'model.mjs'
            model.write_text(source.replace('declare var ', 'var ').replace(': unknown;', ';'))
            node = subprocess.run([NODE, '--input-type=module', '-e', oracle, model.as_uri()],
                                  capture_output=True, text=True)
            self.assertEqual(node.returncode, 0, (source, node.stderr))

    def test_without_callable_evidence_no_ambient_projection(self):
        with tempfile.TemporaryDirectory(dir=BUILD) as temporary:
            base = initializer_write_in_callback()
            fixture = Module(base.instructions[4:], functions=base.functions,
                             pool_strings=base.pool_strings, exports=base.exports)
            run, record, _ = self.export(Path(temporary), fixture, 'early-callback')
            self.assertEqual(run.returncode, 3, run.stderr)
            self.assertEqual(record['source_status'], 3, record)
            self.assertIn({'domain': 'abcd::source::ModuleAliasError', 'value': 5},
                          record['source_failure']['causes'])


if __name__ == '__main__':
    unittest.main()
