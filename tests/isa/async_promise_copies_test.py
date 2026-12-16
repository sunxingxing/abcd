#!/usr/bin/env python3
# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0

"""Async completions whose private promise alias is re-copied before almost
every instruction (`mov alias, promise`), including inside the await protocol
and between a resolve and its return. A newer ArkTS compiler emits this layout;
local es2abc does not, so the bodies are built with the test-only ABC writer.
Run with --generate to rewrite the fixtures and manifest."""
import argparse
import hashlib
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
ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT/'tests/support/abc'))
sys.path.insert(0, str(ROOT/'tests/support/isa'))
from builder import Catch, FunctionCode, FunctionKind, Instruction, Label, Module, Profile, build
from oracle_evidence import record_node
BUILD = build_dir()
FIX = ROOT/'tests/fixtures/isa/async_promise_copies'
HARNESS = ROOT/'tests/integration/async_promise_copies.mjs'

def sha(p):
    return hashlib.sha256(Path(p).read_bytes()).hexdigest()

def catalog():
    names = {int(v): n for n, v in re.findall(r'\bk(\w+)\s*=\s*(\d+)', (BUILD/'generated/abcd/abc/generated_isa.h').read_text())}
    return {names[r['opcode']]: r for line in subprocess.check_output([tool(BUILD, "isa_coverage_probe"), '--catalog'], text=True).splitlines() if (r := json.loads(line))}

def op(c, name, *operands, target=None):
    spec = c[name]; fmt = spec['format'][:-1] if target is not None else spec['format']
    assert len(operands) == len(fmt)
    bits = shift = 0
    for value, field in zip(operands, fmt):
        assert 0 <= value < 1 << field['width']
        bits |= value << shift; shift += field['width']
    return Instruction(spec['opcode'], bits.to_bytes((shift + 7)//8, 'little'), target,
                       spec['format'][-1]['width']//8 if target is not None else 0,
                       opcode_width=2 if spec['prefix'] is not None else 1)

T, OK, ELSE, END, HEND = (Label(i) for i in range(5))
# Each case: source, registers, parameter count, body builder. v0 holds the
# promise and v1 its private copy; parameters follow func/new.target/this.
def awaited(c):
    # v2 value, v3 mode, v4 caught, v5 THROW mode; a = v9, b = v10.
    cp = op(c, 'MOV_V4_V4', 1, 0)
    return (op(c, 'ASYNCFUNCTIONENTER'), op(c, 'STA_V8', 0), T,
        op(c, 'LDAI_IMM32', 1), op(c, 'STA_V8', 5), cp,
        op(c, 'LDA_V8', 9), cp, op(c, 'CALLARG0_IMM8', 0), cp,
        op(c, 'ASYNCFUNCTIONAWAITUNCAUGHT_V8', 0), cp, op(c, 'SUSPENDGENERATOR_V8', 0), cp,
        op(c, 'LDA_V8', 0), op(c, 'RESUMEGENERATOR'), op(c, 'STA_V8', 2), cp,
        op(c, 'LDA_V8', 0), op(c, 'GETRESUMEMODE'), op(c, 'STA_V8', 3), cp,
        op(c, 'LDA_V8', 5), op(c, 'EQ_IMM8_V8', 1, 3), cp, op(c, 'JEQZ_IMM8', target=OK),
        op(c, 'LDA_V8', 2), op(c, 'THROW_PREF_NONE'),
        OK, cp, op(c, 'LDUNDEFINED'), op(c, 'STRICTEQ_IMM8_V8', 2, 2), cp, op(c, 'JEQZ_IMM8', target=ELSE),
        op(c, 'LDA_V8', 10), op(c, 'ASYNCFUNCTIONRESOLVE_V8', 0), cp, op(c, 'RETURN'),
        ELSE, cp, op(c, 'LDA_V8', 2), op(c, 'ASYNCFUNCTIONRESOLVE_V8', 0), cp, op(c, 'RETURN'),
        END, op(c, 'STA_V8', 4), op(c, 'LDA_V8', 4), op(c, 'ASYNCFUNCTIONREJECT_V8', 1), op(c, 'RETURN'), HEND)
def thrown(c):
    # The protected range ends in a throw: no trailing settlement. v2 caught; a = v6.
    cp = op(c, 'MOV_V4_V4', 1, 0)
    return (op(c, 'ASYNCFUNCTIONENTER'), op(c, 'STA_V8', 0), T,
        cp, op(c, 'LDUNDEFINED'), cp, op(c, 'STRICTEQ_IMM8_V8', 0, 6), cp, op(c, 'JEQZ_IMM8', target=OK),
        op(c, 'LDAI_IMM32', 1), op(c, 'ASYNCFUNCTIONRESOLVE_V8', 0), cp, op(c, 'RETURN'),
        OK, cp, op(c, 'LDA_V8', 6), cp, op(c, 'THROW_PREF_NONE'),
        END, op(c, 'STA_V8', 2), op(c, 'LDA_V8', 2), op(c, 'ASYNCFUNCTIONREJECT_V8', 1), op(c, 'RETURN'), HEND)
def reused(c):
    # v0 also serves as a temporary between its own save and restore; the
    # completion handler settles through the alias v1. a = v9, b = v10.
    return (op(c, 'ASYNCFUNCTIONENTER'), op(c, 'STA_V8', 0), T,
        op(c, 'MOV_V4_V4', 1, 0),
        op(c, 'LDAI_IMM32', 1), op(c, 'STA_V8', 5),
        op(c, 'LDAI_IMM32', 1), op(c, 'STA_V8', 0),
        op(c, 'LDA_V8', 9), op(c, 'ADD2_IMM8_V8', 0, 0), op(c, 'STA_V8', 2),
        op(c, 'MOV_V4_V4', 0, 1),
        op(c, 'LDA_V8', 10), op(c, 'CALLARG1_IMM8_V8', 1, 2),
        op(c, 'ASYNCFUNCTIONAWAITUNCAUGHT_V8', 0), op(c, 'SUSPENDGENERATOR_V8', 0),
        op(c, 'LDA_V8', 0), op(c, 'RESUMEGENERATOR'), op(c, 'STA_V8', 3),
        op(c, 'LDA_V8', 0), op(c, 'GETRESUMEMODE'), op(c, 'STA_V8', 4),
        op(c, 'LDA_V8', 5), op(c, 'EQ_IMM8_V8', 2, 4), op(c, 'JEQZ_IMM8', target=OK),
        op(c, 'LDA_V8', 3), op(c, 'THROW_PREF_NONE'),
        OK, op(c, 'LDA_V8', 3), op(c, 'ADD2_IMM8_V8', 3, 2),
        op(c, 'ASYNCFUNCTIONRESOLVE_V8', 0), op(c, 'RETURN'),
        END, op(c, 'STA_V8', 3), op(c, 'LDA_V8', 3), op(c, 'ASYNCFUNCTIONREJECT_V8', 1), op(c, 'RETURN'), HEND)
CASES = {
    'awaited': ('export async function f(a, b) {\n  const v = await a();\n  if (v === undefined) return b;\n  return v;\n}\n', 6, 2, awaited),
    'reused': ('export async function f(a, b) {\n  const t = 1 + a;\n  const v = await b(t);\n  return t + v;\n}\n', 6, 2, reused),
    'thrown': ('export async function f(a) {\n  if (a === undefined) return 1;\n  throw a;\n}\n', 3, 1, thrown),
}

def module(name, profile, aliases=0, dead_reads=0):
    c = catalog(); _, registers, arity, body = CASES[name]
    code = body(c)
    if aliases:
        # The test cases originally read their parameters in v9 and v10.
        # Move those into the old slots after widening the local frame. The
        # async state travels through an arbitrary chain before v1 saves it.
        first = 11
        parameter = registers + 3
        registers = first + aliases
        move = lambda dst, src: op(c, 'MOV_V16_V16', dst, src)
        copies = tuple(move(first + n, first + n - 1 if n else 0)
                       for n in range(aliases))
        arguments = tuple(move(parameter + n, registers + 3 + n)
                          for n in range(arity))
        entry = code.index(T) + 1
        code = code[:entry] + copies + (move(1, registers - 1), move(0, 1)) + arguments + code[entry:]
    if dead_reads:
        after = Label(5)
        entry = code.index(T) + 1
        # No normal, exception or resume path enters these computations.
        # They still have ordinary operands in the promise's original slot.
        ordinary = (op(c, 'LDUNDEFINED'), op(c, 'STA_V8', 0), op(c, 'LDUNDEFINED'),
                    op(c, 'STRICTEQ_IMM8_V8', 0, 0))
        code = (code[:entry] + (op(c, 'MOV_V4_V4', 1, 0), op(c, 'JMP_IMM16', target=after))
                + ordinary * dead_reads + (after,) + code[entry:])
    child = FunctionCode('f', code, kind=FunctionKind.ASYNC, registers=registers, arguments=3 + arity,
                         catches=(Catch(T, END, END, HEND),))
    return Module((op(c, 'DEFINEFUNC_IMM8_ID16_IMM8', 0, 1, arity), op(c, 'STMODULEVAR_IMM8', 0),
                   op(c, 'RETURNUNDEFINED')), profile=profile, functions=(child,), exports=('f',), pool_strings=('p',))

def generate():
    FIX.mkdir(parents=True, exist_ok=True); entries = []
    for name, case in CASES.items():
        text = FIX/f'{name}.js'; text.write_text(case[0])
        for profile in (Profile.DYNAMIC1206, Profile.DYNAMIC2400):
            path = FIX/f'{name}-{profile.name.lower()}.abc'
            path.write_bytes(build(module(name, profile))[0])
            entries.append({'path': path.name, 'sha256': sha(path), 'source': text.name, 'source_sha256': sha(text),
                            'origin': 'constructed', 'variant': name, 'profile': profile.name})
    (FIX/'manifest.json').write_text(json.dumps({'fixtures': entries}, indent=1) + '\n')

class AsyncPromiseCopies(unittest.TestCase):
    def test_throwing_prefix(self):
        from dataclasses import replace
        c = catalog()
        oracle = """
            import assert from "node:assert/strict";
            const { f } = await import(process.argv[1]);
            const log = [], marker = new Error();
            let fault = true;
            function fn() { log.push("body"); return 7; }
            Object.defineProperty(fn, "p", {get() {
                log.push("prefix");
                if (fault) throw marker;
            }});
            const result = f(fn);
            assert.ok(result instanceof Promise);
            await assert.rejects(result, e => e === marker);
            fault = false;
            assert.equal(await f(fn), 7);
            assert.deepEqual(log, ["prefix", "prefix", "body"]);
        """
        for copies in ((), (op(c, 'STA_V8', 2), op(c, 'LDA_V8', 2))):
            with self.subTest(copies=len(copies)), tempfile.TemporaryDirectory() as tmp:
                base = module('awaited', Profile.DYNAMIC1206)
                child, = base.functions
                prefix = (op(c, 'LDA_V8', 9), *copies, op(c, 'LDOBJBYNAME_IMM8_ID16', 0, 2))
                child = replace(child, instructions=prefix + child.instructions)
                abc, out = Path(tmp)/'input.abc', Path(tmp)/'out'
                abc.write_bytes(build(replace(base, functions=(child,)))[0])
                run = subprocess.run([tool(BUILD, "abcd"), 'd', abc, '-o', out, '-j', '8',
                                      '--debug-artifacts', '--require-complete'], capture_output=True,
                                     env={**os.environ, 'ABCD_CACHE_DIR': 'off'})
                self.assertEqual(run.returncode, 3, run.stderr)
                row, = [r for r in json.loads((out/'manifest.json').read_text())['records']
                        if r['source_status'] != 2]
                self.assertEqual(row['source_status'], 5, row.get('source_failure'))
                emitted = out/row['approximate_source']
                self.assertIn('before async entry', emitted.read_text())
                subprocess.run(['node', '--input-type=module', '-e', oracle, emitted.as_uri()],
                               check=True, timeout=30)

    def test_original_slot_read_in_dead_code(self):
        with tempfile.TemporaryDirectory() as tmp:
            directory = Path(tmp)
            for profile in (Profile.DYNAMIC1206, Profile.DYNAMIC2400):
                for dead_reads in (1, 200, 201, 400):
                    label = f'dead-reads-{profile.name}-{dead_reads}'
                    with self.subTest(label=label):
                        abc = directory/f'{label}.abc'
                        abc.write_bytes(build(module('awaited', profile, dead_reads=dead_reads))[0])
                        out = directory/label
                        subprocess.run([tool(BUILD, 'abcd'), 'd', abc, '-o', out, '--workers', '8'],
                                       check=True, capture_output=True)
                        rows = json.loads((out/'manifest.json').read_text())['records']
                        row = next(r for r in rows if r['source_status'] != 2)
                        self.assertTrue(row['source_complete'], row.get('source_failure'))
                        observed = json.loads(subprocess.check_output(
                            ['node', HARNESS, 'awaited', FIX/'awaited.js', out/row['source']], text=True, timeout=60))
                        self.assertGreater(observed['cases'], 0)

    def test_wide_copy_chains(self):
        with tempfile.TemporaryDirectory() as tmp:
            directory = Path(tmp)
            for name in ('awaited', 'reused'):
                original = FIX/f'{name}.js'
                for profile in (Profile.DYNAMIC1206, Profile.DYNAMIC2400):
                    for aliases in (60, 62, 200, 201, 400, 800):
                        label = f'{name}-{profile.name}-{aliases}'
                        with self.subTest(label=label):
                            abc = directory/f'{label}.abc'
                            abc.write_bytes(build(module(name, profile, aliases))[0])
                            out = directory/label
                            subprocess.run([tool(BUILD, "abcd"), abc, out, '--value-source'],
                                           check=True, capture_output=True)
                            rows = json.loads((out/'manifest.json').read_text())['records']
                            row = next(r for r in rows if r['source_status'] != 2)
                            self.assertTrue(row['source_complete'], row.get('source_failure'))
                            observed = json.loads(subprocess.check_output(
                                ['node', HARNESS, name, original, out/row['source']],
                                text=True, timeout=60))
                            self.assertGreater(observed['cases'], 0)

    def test_sources(self):
        manifest = json.loads((FIX/'manifest.json').read_text())
        self.assertEqual({e['variant'] for e in manifest['fixtures']}, set(CASES))
        with tempfile.TemporaryDirectory() as tmp:
            for n, e in enumerate(manifest['fixtures']):
                with self.subTest(fixture=e['path']):
                    abc, original = FIX/e['path'], FIX/e['source']
                    self.assertEqual(sha(abc), e['sha256']); self.assertEqual(sha(original), e['source_sha256'])
                    self.assertEqual(original.read_text(), CASES[e['variant']][0])
                    self.assertEqual(build(module(e['variant'], Profile[e['profile']]))[0], abc.read_bytes())
                    out = Path(tmp)/str(n)
                    subprocess.run([tool(BUILD, "abcd"), abc, out, '--value-source'], check=True, capture_output=True)
                    records = [r for r in json.loads((out/'manifest.json').read_text())['records'] if r.get('source_status') != 2]
                    self.assertEqual(len(records), 1); self.assertEqual(records[0]['source_status'], 0, records[0].get('source_failure'))
                    emitted = out/records[0]['source']
                    subprocess.run(['node', '--check', emitted], check=True, capture_output=True)
                    observed = json.loads(subprocess.check_output(
                        ['node', HARNESS, e['variant'], original, emitted], text=True, timeout=60))
                    record_node(abc, out, original, __file__, observed['cases'], tool(BUILD, "abcd"), dependencies=[HARNESS])

if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('--generate', action='store_true')
    parser.add_argument('--build', type=Path, default=BUILD)
    args, rest = parser.parse_known_args()
    BUILD = args.build.resolve()
    if args.generate: generate()
    else: unittest.main(argv=[sys.argv[0]] + rest)
