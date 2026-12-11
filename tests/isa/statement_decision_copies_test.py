#!/usr/bin/env python3
# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0

"""A short-circuit condition whose predicates are statements and whose false
edge is the loop back edge, so that edge carries the loop variable's phi copy.
Each predicate is evaluated once and the copy runs only on the continuing path.
Local es2abc does not emit this layout (the value of `a && !b` joins with the
materialized Boolean), so the body is built with the test-only ABC writer.
Run with --generate to rewrite the fixtures and manifest."""
import argparse
import hashlib
import json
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
FIX = ROOT/'tests/fixtures/isa/statement_decision_copies'
HARNESS = ROOT/'tests/integration/statement_decision_copies.mjs'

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

LOOP, EXIT, EARLY, NEXT, FIRST, SECOND, FALSE_ARM, TAIL, THIRD = (Label(i) for i in range(9))
SOURCE = """export function f(x) {
  for (let i = x.items.length; --i >= 0;) {
    const a = x.items[i];
    let b = null;
    if (i < x.limit) {
      b = x.get(i);
    }
    if ((b == null && a != null) || (b != null && a != null && !a.eq(b))) {
      return false;
    }
  }
  if (x.done()) {
    return false;
  }
  return true;
}
"""
ITEMS, LIMIT, GET, EQ, LENGTH, DONE = 2, 3, 4, 5, 6, 7
def body(c):
    # v0 = 0, v1 = i, v2 = a, v3 = b, v4 = condition value; x = v8.
    return (op(c, 'LDAI_IMM32', 0), op(c, 'STA_V8', 0), op(c, 'LDA_V8', 8), op(c, 'LDOBJBYNAME_IMM8_ID16', 30, ITEMS),
        op(c, 'LDOBJBYNAME_IMM8_ID16', 32, LENGTH), op(c, 'STA_V8', 1),
        LOOP, op(c, 'LDA_V8', 1), op(c, 'DEC_IMM8', 0), op(c, 'STA_V8', 1), op(c, 'LDA_V8', 0),
        op(c, 'GREATEREQ_IMM8_V8', 1, 1), op(c, 'JEQZ_IMM16', target=EXIT),
        op(c, 'LDA_V8', 8), op(c, 'LDOBJBYNAME_IMM8_ID16', 2, ITEMS), op(c, 'STA_V8', 2),
        op(c, 'LDA_V8', 1), op(c, 'LDOBJBYVALUE_IMM8_V8', 4, 2), op(c, 'STA_V8', 2),
        op(c, 'LDNULL'), op(c, 'STA_V8', 3),
        op(c, 'LDA_V8', 8), op(c, 'LDOBJBYNAME_IMM8_ID16', 6, LIMIT), op(c, 'LESS_IMM8_V8', 8, 1),
        op(c, 'JEQZ_IMM16', target=FIRST),
        op(c, 'LDA_V8', 8), op(c, 'LDOBJBYNAME_IMM8_ID16', 9, GET), op(c, 'CALLTHIS1_IMM8_V8_V8', 11, 8, 1), op(c, 'STA_V8', 3),
        FIRST, op(c, 'LDNULL'), op(c, 'EQ_IMM8_V8', 13, 3), op(c, 'STA_V8', 4),
        op(c, 'CALLRUNTIME_ISFALSE_PREF_IMM8', 14), op(c, 'JNEZ_IMM16', target=SECOND),
        op(c, 'LDNULL'), op(c, 'NOTEQ_IMM8_V8', 15, 2), op(c, 'STA_V8', 4),
        SECOND, op(c, 'LDA_V8', 4), op(c, 'CALLRUNTIME_ISTRUE_PREF_IMM8', 16), op(c, 'JNEZ_IMM16', target=EARLY),
        op(c, 'LDNULL'), op(c, 'NOTEQ_IMM8_V8', 17, 3), op(c, 'STA_V8', 4),
        op(c, 'CALLRUNTIME_ISFALSE_PREF_IMM8', 18), op(c, 'JNEZ_IMM16', target=THIRD),
        op(c, 'LDNULL'), op(c, 'NOTEQ_IMM8_V8', 19, 2), op(c, 'STA_V8', 4),
        THIRD, op(c, 'LDA_V8', 4), op(c, 'CALLRUNTIME_ISFALSE_PREF_IMM8', 20), op(c, 'JNEZ_IMM16', target=NEXT),
        op(c, 'LDA_V8', 2), op(c, 'LDOBJBYNAME_IMM8_ID16', 21, EQ), op(c, 'CALLTHIS1_IMM8_V8_V8', 23, 2, 3),
        op(c, 'CALLRUNTIME_ISTRUE_PREF_IMM8', 25), op(c, 'JNEZ_IMM16', target=FALSE_ARM),
        op(c, 'LDTRUE'), op(c, 'STA_V8', 4), op(c, 'JMP_IMM16', target=NEXT),
        FALSE_ARM, op(c, 'LDFALSE'), op(c, 'STA_V8', 4),
        NEXT, op(c, 'LDA_V8', 4), op(c, 'CALLRUNTIME_ISFALSE_PREF_IMM8', 26), op(c, 'JNEZ_IMM16', target=LOOP),
        EARLY, op(c, 'LDFALSE'), op(c, 'RETURN'),
        EXIT, op(c, 'LDA_V8', 8), op(c, 'LDOBJBYNAME_IMM8_ID16', 34, DONE), op(c, 'CALLTHIS0_IMM8_V8', 36, 8),
        op(c, 'CALLRUNTIME_ISFALSE_PREF_IMM8', 38), op(c, 'JNEZ_IMM16', target=TAIL), op(c, 'LDFALSE'), op(c, 'RETURN'),
        TAIL, op(c, 'LDTRUE'), op(c, 'RETURN'))

def module(profile):
    c = catalog()
    child = FunctionCode('f', body(c), kind=FunctionKind.BASE_CONSTRUCTOR, registers=5, arguments=4)
    return Module((op(c, 'DEFINEFUNC_IMM8_ID16_IMM8', 0, 1, 1), op(c, 'STMODULEVAR_IMM8', 0), op(c, 'RETURNUNDEFINED')),
                  profile=profile, functions=(child,), exports=('f',), pool_strings=('items', 'limit', 'get', 'eq', 'length', 'done'))

def generate():
    FIX.mkdir(parents=True, exist_ok=True); entries = []
    text = FIX/'loop.js'; text.write_text(SOURCE)
    for profile in (Profile.DYNAMIC1206, Profile.DYNAMIC2400):
        path = FIX/f'loop-{profile.name.lower()}.abc'
        path.write_bytes(build(module(profile))[0])
        entries.append({'path': path.name, 'sha256': sha(path), 'source': text.name, 'source_sha256': sha(text),
                        'origin': 'constructed', 'profile': profile.name})
    (FIX/'manifest.json').write_text(json.dumps({'fixtures': entries}, indent=1) + '\n')

class StatementDecisionCopies(unittest.TestCase):
    def test_sources(self):
        manifest = json.loads((FIX/'manifest.json').read_text())
        self.assertEqual(len(manifest['fixtures']), 2)
        with tempfile.TemporaryDirectory() as tmp:
            for n, e in enumerate(manifest['fixtures']):
                with self.subTest(fixture=e['path']):
                    abc, original = FIX/e['path'], FIX/e['source']
                    self.assertEqual(sha(abc), e['sha256']); self.assertEqual(sha(original), e['source_sha256'])
                    self.assertEqual(original.read_text(), SOURCE)
                    self.assertEqual(build(module(Profile[e['profile']]))[0], abc.read_bytes())
                    out = Path(tmp)/str(n)
                    subprocess.run([tool(BUILD, "abcd"), abc, out, '--value-source'], check=True, capture_output=True)
                    records = [r for r in json.loads((out/'manifest.json').read_text())['records'] if r.get('source_status') != 2]
                    self.assertEqual(len(records), 1); self.assertEqual(records[0]['source_status'], 0, records[0].get('source_failure'))
                    emitted = out/records[0]['source']
                    subprocess.run(['node', '--check', emitted], check=True, capture_output=True)
                    observed = json.loads(subprocess.check_output(['node', HARNESS, original, emitted], text=True, timeout=60))
                    record_node(abc, out, original, __file__, observed['cases'], tool(BUILD, "abcd"), dependencies=[HARNESS])

if __name__ == '__main__':
    parser = argparse.ArgumentParser(); parser.add_argument('--generate', action='store_true')
    args, rest = parser.parse_known_args()
    if args.generate: generate()
    else: unittest.main(argv=[sys.argv[0]] + rest)
