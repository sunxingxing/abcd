#!/usr/bin/env python3
# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0

"""Deprecated (PREF 0xfc) instruction forms, built with the test-only ABC
writer because es2abc no longer emits them. Each module exports `f`, whose
body applies one deprecated instruction to its parameter registers and returns
the accumulator. The oracle is ordinary JavaScript with the pinned
interpreter's semantics for that form; deprecated_source.mjs compares both
over a per-family input set."""
import argparse
import hashlib
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from isa_paths import build_dir, tool
sys.dont_write_bytecode = True
ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT/'tests/support/abc'))
sys.path.insert(0, str(ROOT/'tests/support/isa'))
from builder import FunctionCode, FunctionKind, Instruction, Module, Profile, build
from oracle_evidence import record_node
BUILD = build_dir()
FIX = ROOT/'tests/fixtures/isa/deprecated_source'
HARNESS = ROOT/'tests/integration/deprecated_source.mjs'
SCRIPT_HARNESS = ROOT/'tests/integration/global_scripts.mjs'
# Bodies use one local register unless stated, so parameters start at v4
# (after func, new.target, this). Each case: body instructions, parameter
# count, harness family, equivalent source, local registers.
def single(name, operands, arity, family, body):
    return name, ([(name, operands)], arity, family, body, 1)
NAME = 2  # Regional slot of the first pool string ('p'), after both methods.
CASES = dict([
    single('DEPRECATED_INC_PREF_V8', (4,), 1, 'unary', 'return ++a;'),
    single('DEPRECATED_DEC_PREF_V8', (4,), 1, 'unary', 'return --a;'),
    single('DEPRECATED_NEG_PREF_V8', (4,), 1, 'unary', 'return -a;'),
    single('DEPRECATED_NOT_PREF_V8', (4,), 1, 'unary', 'return ~a;'),
    single('DEPRECATED_TONUMBER_PREF_V8', (4,), 1, 'unary', 'return +a;'),
    # Postfix increment yields ToNumeric of the old value.
    single('DEPRECATED_TONUMERIC_PREF_V8', (4,), 1, 'unary', 'return a++;'),
    # DEPRECATED_CALL_INITIALIZE: callee register, then argument registers.
    single('DEPRECATED_CALLARG0_PREF_V8', (4,), 1, 'call', 'return a();'),
    single('DEPRECATED_CALLARG1_PREF_V8_V8', (4, 5), 2, 'call', 'return a(b);'),
    single('DEPRECATED_CALLARGS2_PREF_V8_V8_V8', (4, 5, 6), 3, 'call', 'return a(b, c);'),
    single('DEPRECATED_CALLARGS3_PREF_V8_V8_V8_V8', (4, 5, 6, 7), 4, 'call', 'return a(b, c, d);'),
    # Count excludes the callee; arguments follow it.
    single('DEPRECATED_CALLRANGE_PREF_IMM16_V8', (2, 4), 3, 'call', 'return a(b, c);'),
    single('DEPRECATED_LDOBJBYNAME_PREF_ID32_V8', (NAME, 4), 1, 'named', 'return a.p;'),
    single('DEPRECATED_DELOBJPROP_PREF_V8_V8', (4, 5), 2, 'delete', 'return delete a[b];'),
    single('DEPRECATED_DYNAMICIMPORT_PREF_V8', (4,), 1, 'import', 'return import(a);'),
    ('DEPRECATED_COPYDATAPROPERTIES_PREF_V8_V8',
     ([('CREATEEMPTYOBJECT', ()), ('STA_V8', (0,)), ('DEPRECATED_COPYDATAPROPERTIES_PREF_V8_V8', (0, 4))],
      1, 'spread', 'return {...a};', 1)),
    # Count includes the receiver: callee v0, this v1, one argument v2.
    ('DEPRECATED_CALLTHISRANGE_PREF_IMM16_V8',
     ([('DEPRECATED_LDOBJBYNAME_PREF_ID32_V8', (NAME, 6)), ('STA_V8', (0,)), ('MOV_V8_V8', (1, 6)),
       ('MOV_V8_V8', (2, 7)), ('DEPRECATED_CALLTHISRANGE_PREF_IMM16_V8', (2, 0))], 2, 'method', 'return a.p(b);', 3)),
    # CallSpread(callee v0, this v1, private array v2), as APPLY; a is v7.
    ('DEPRECATED_CALLSPREAD_PREF_V8_V8_V8',
     ([('DEPRECATED_LDOBJBYNAME_PREF_ID32_V8', (NAME, 7)), ('STA_V8', (0,)), ('MOV_V8_V8', (1, 7)),
       ('CREATEEMPTYARRAY_IMM8', (0,)), ('STA_V8', (2,)), ('LDAI_IMM32', (0,)), ('STA_V8', (3,)), ('LDA_V8', (8,)),
       ('STARRAYSPREAD_V8_V8', (2, 3)), ('DEPRECATED_CALLSPREAD_PREF_V8_V8_V8', (0, 1, 2))], 2, 'spreadcall', 'return a.p(...b);', 4)),
])
# DEPRECATED_STLEXVAR stores parameter a into a fresh environment captured by
# arrow g (method index 2, after main and f); DEPRECATED_POPLEXENV restores
# the outer environment before the call, which the arrow's closure survives.
def captured(store, operands):
    body = [('NEWLEXENV_IMM8', (2,)), (store, operands), ('DEFINEFUNC_IMM8_ID16_IMM8', (0, 2, 0)),
            ('STA_V8', (0,)), ('DEPRECATED_POPLEXENV_PREF_NONE', ()), ('CALLARG0_IMM8', (1,))]
    return store, (body, 1, 'unary', 'let x = a;\n  const g = () => x;\n  return g();', 1)
CASES.update(dict([
    captured('DEPRECATED_STLEXVAR_PREF_IMM4_IMM4_V8', (0, 1, 4)),
    captured('DEPRECATED_STLEXVAR_PREF_IMM8_IMM8_V8', (0, 1, 4)),
    captured('DEPRECATED_STLEXVAR_PREF_IMM16_IMM16_V8', (0, 1, 4)),
]))
# es2abc's tagged-template sequence (strings v0, raw v1, both from pool 'p',
# pair array v2), with the pair array read from a register. a is v8, b is v9.
DEFINE = 'CALLRUNTIME_DEFINEFIELDBYVALUE_PREF_IMM8_V8_V8'
CASES['DEPRECATED_GETTEMPLATEOBJECT_PREF_V8'] = ([
    ('CREATEEMPTYARRAY_IMM8', (0,)), ('STA_V8', (0,)), ('CREATEEMPTYARRAY_IMM8', (1,)), ('STA_V8', (1,)),
    ('LDA_STR_ID16', (NAME,)), ('STA_V8', (2,)), ('LDAI_IMM32', (0,)), ('STA_V8', (3,)),
    ('LDA_V8', (2,)), (DEFINE, (2, 3, 0)), ('LDA_STR_ID16', (NAME,)), (DEFINE, (4, 3, 1)),
    ('LDA_STR_ID16', (NAME,)), ('STA_V8', (2,)), ('LDAI_IMM32', (1,)), ('STA_V8', (4,)),
    ('LDA_V8', (2,)), (DEFINE, (6, 4, 0)), ('LDA_STR_ID16', (NAME,)), (DEFINE, (8, 4, 1)),
    ('CREATEEMPTYARRAY_IMM8', (10,)), ('STA_V8', (2,)), ('LDA_V8', (0,)), (DEFINE, (11, 3, 2)),
    ('LDA_V8', (1,)), (DEFINE, (13, 4, 2)), ('DEPRECATED_GETTEMPLATEOBJECT_PREF_V8', (2,)),
    ('STA_V8', (0,)), ('LDA_V8', (8,)), ('CALLARGS2_IMM8_V8_V8', (16, 0, 9))],
    2, 'template', 'return a`p${b}p`;', 5)
# STOWNBYNAMEWITHNAMESET (both widths; no longer emitted by the pinned
# es2abc) defines the helper function as own property 'p' and renames it to
# the key. With the helper at method index 2, pool string 'p' is regional slot 3.
for store, cache in (('STOWNBYNAMEWITHNAMESET_IMM8_ID16_V8', 1), ('STOWNBYNAMEWITHNAMESET_IMM16_ID16_V8', 1)):
    CASES[store] = ([('CREATEEMPTYOBJECT', ()), ('STA_V8', (0,)), ('DEFINEFUNC_IMM8_ID16_IMM8', (0, 2, 1)),
                     (store, (cache, 3, 0)), ('LDA_V8', (0,))], 1, 'object',
                    'return {p: function (x) {\n    return x;\n  }};', 1)
# Helper functions after f, by variant: (name, body, kind).
HELPERS = {name: (('g', [('LDLEXVAR_IMM4_IMM4', (0, 1))], 'ARROW'),)
           for name in CASES if name.startswith('DEPRECATED_STLEXVAR')}
# The renamed function is anonymous ('#*#' in es2abc's naming), as the older
# compilers emitted it.
HELPERS.update({name: (('#*#', [('LDA_V8', (4,))], 'BASE_CONSTRUCTOR', 1),)
                for name in CASES if name.startswith('STOWNBYNAMEWITHNAMESET')})
PARAMETERS = 'abcd'
# Script records (no module field), observed by global_scripts.mjs. Pool slots
# follow main and k: p=2, q=3, K=4, scriptObservation=5. The class record form
# initializes a mutable binding exactly like LET (both pass isConst false).
SCRIPTS = {'DEPRECATED_GLOBAL_RECORDS': (
    [('LDAI_IMM32', (1,)), ('DEPRECATED_STLETTOGLOBALRECORD_PREF_ID32', (2,)),
     ('LDAI_IMM32', (2,)), ('DEPRECATED_STCONSTTOGLOBALRECORD_PREF_ID32', (3,)),
     ('DEFINEFUNC_IMM8_ID16_IMM8', (0, 1, 0)), ('DEPRECATED_STCLASSTOGLOBALRECORD_PREF_ID32', (4,)),
     ('LDGLOBAL', ()), ('STA_V8', (0,)), ('CREATEEMPTYARRAY_IMM8', (1,)), ('STA_V8', (1,)),
     ('TRYLDGLOBALBYNAME_IMM8_ID16', (2, 2)), ('STOWNBYINDEX_IMM8_V8_IMM16', (3, 1, 0)),
     ('TRYLDGLOBALBYNAME_IMM8_ID16', (5, 3)), ('STOWNBYINDEX_IMM8_V8_IMM16', (6, 1, 1)),
     ('TRYLDGLOBALBYNAME_IMM8_ID16', (8, 4)), ('TYPEOF_IMM8', (9,)), ('STOWNBYINDEX_IMM8_V8_IMM16', (10, 1, 2)),
     ('LDA_V8', (1,)), ('STOBJBYNAME_IMM8_ID16_V8', (12, 5, 0)), ('RETURNUNDEFINED', ())],
    ('p', 'q', 'K', 'scriptObservation'),
    '"use strict";\nlet p = 1;\nconst q = 2;\nlet K = function k() {};\n'
    'globalThis.scriptObservation = [p, q, typeof K];\n',
    ['DEPRECATED_STLETTOGLOBALRECORD_PREF_ID32', 'DEPRECATED_STCONSTTOGLOBALRECORD_PREF_ID32',
     'DEPRECATED_STCLASSTOGLOBALRECORD_PREF_ID32'])}

def sha(p):
    return hashlib.sha256(Path(p).read_bytes()).hexdigest()

def catalog():
    import re
    names = {int(v): n for n, v in re.findall(r'\bk(\w+)\s*=\s*(\d+)', (BUILD/'generated/abcd/abc/generated_isa.h').read_text())}
    return {names[r['opcode']]: r for line in subprocess.check_output([tool(BUILD, "isa_coverage_probe"), '--catalog'], text=True).splitlines() if (r := json.loads(line))}

def encode(spec, operands=()):
    assert len(operands) == len(spec['format'])
    bits = shift = 0
    for value, field in zip(operands, spec['format']):
        assert 0 <= value < 1 << field['width']
        bits |= value << shift; shift += field['width']
    return Instruction(spec['opcode'], bits.to_bytes((shift + 7)//8, 'little'), opcode_width=2 if spec['prefix'] is not None else 1)

def module(name, profile):
    c = catalog()
    if name in SCRIPTS:
        body, pool, _, _ = SCRIPTS[name]
        k = FunctionCode('k', (encode(c['RETURNUNDEFINED']),))
        return Module(tuple(encode(c[op], operands) for op, operands in body), registers=2, profile=profile,
                      functions=(k,), pool_strings=pool, script=True)
    body, arity, _, _, registers = CASES[name]
    child = FunctionCode('f', tuple(encode(c[op], operands) for op, operands in body) + (encode(c['RETURN']),),
                         registers=registers, arguments=3 + arity)
    helpers = tuple(FunctionCode(n, tuple(encode(c[op], operands) for op, operands in code) + (encode(c['RETURN']),),
                                 kind=FunctionKind[kind], arguments=3 + (rest[0] if rest else 0))
                    for n, code, kind, *rest in HELPERS.get(name, ()))
    return Module((encode(c['DEFINEFUNC_IMM8_ID16_IMM8'], (0, 1, arity)), encode(c['STMODULEVAR_IMM8'], (0,)),
                   encode(c['RETURNUNDEFINED'])), profile=profile, functions=(child,) + helpers, exports=('f',),
                  pool_strings=('p',))

def source(name):
    if name in SCRIPTS: return SCRIPTS[name][2]
    _, arity, _, body, _ = CASES[name]
    return f'export function f({", ".join(PARAMETERS[:arity])}) {{\n  {body}\n}}\n'

def generate():
    c = catalog(); entries = []
    FIX.mkdir(parents=True, exist_ok=True)
    variants = [(name, case[2], [name]) for name, case in CASES.items()]
    variants += [(name, 'script', script[3]) for name, script in SCRIPTS.items()]
    for name, family, opcodes in variants:
        text = FIX/f'{name.lower()}.js'; text.write_text(source(name))
        for profile in (Profile.DYNAMIC1206, Profile.DYNAMIC2400):
            path = FIX/f'{name.lower()}-{profile.name.lower()}.abc'
            path.write_bytes(build(module(name, profile))[0])
            entries.append({'path': path.name, 'sha256': sha(path), 'source': text.name, 'source_sha256': sha(text),
                            'origin': 'constructed', 'variant': name, 'family': family, 'profile': profile.name,
                            'opcodes': [c[op]['opcode'] for op in opcodes]})
    (FIX/'manifest.json').write_text(json.dumps({'fixtures': entries}, indent=1) + '\n')
    p = ROOT/'tests/isa/coverage_manifest.json'; registry = json.loads(p.read_text())
    prefix = 'tests/fixtures/isa/deprecated_source/'
    registry['fixtures'] = [e for e in registry['fixtures'] if not e['path'].startswith(prefix)]
    for e in entries:
        registry['fixtures'].append({'path': prefix + e['path'], 'sha256': e['sha256'],
            'opcodes': e['opcodes'], 'classification': 'Unmeasured', 'oracles': {},
            'note': 'Classification comes from executed occurrence evidence, never this registration.'})
    producer = {'test': 'isa_deprecated_source_test', 'producer': 'tests/isa/deprecated_source_test.py'}
    if producer not in registry['oracle_producers']: registry['oracle_producers'].append(producer)
    p.write_text(json.dumps(registry, indent=2) + '\n')

class DeprecatedSource(unittest.TestCase):
    def test_complete_differentials(self):
        manifest = json.loads((FIX/'manifest.json').read_text())
        self.assertEqual({e['variant'] for e in manifest['fixtures']}, set(CASES) | set(SCRIPTS))
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            for n, e in enumerate(manifest['fixtures']):
                with self.subTest(fixture=e['path']):
                    abc = FIX/e['path']; original = FIX/e['source']
                    self.assertEqual(sha(abc), e['sha256']); self.assertEqual(sha(original), e['source_sha256'])
                    self.assertEqual(original.read_text(), source(e['variant']))
                    self.assertEqual(build(module(e['variant'], Profile[e['profile']]))[0], abc.read_bytes())
                    out = root/str(n)
                    subprocess.run([tool(BUILD, "abcd"), abc, out, '--value-source'], check=True, capture_output=True)
                    records = [r for r in json.loads((out/'manifest.json').read_text())['records'] if r.get('source_status') != 2]
                    self.assertEqual(len(records), 1); self.assertEqual(records[0]['source_status'], 0, records[0].get('source_failure'))
                    emitted = out/records[0]['source']
                    subprocess.run(['node', '--check', emitted], check=True, capture_output=True)
                    harness, kind = (SCRIPT_HARNESS, 'deprecated_records') if e['family'] == 'script' else (HARNESS, e['family'])
                    cases = json.loads(subprocess.check_output(['node', harness, original, emitted, kind], text=True))['cases']
                    record_node(abc, out, original, __file__, cases, tool(BUILD, "abcd"), dependencies=[harness])

if __name__ == '__main__':
    parser = argparse.ArgumentParser(); parser.add_argument('--generate', action='store_true'); args = parser.parse_args()
    if args.generate: generate()
    else: unittest.main(argv=[sys.argv[0]])
