#!/usr/bin/env python3
"""Certified lexical resets and carried closure semantics."""
import json
import os
from pathlib import Path
import re
import struct
import subprocess
import sys
import tempfile
import unittest
import zlib
sys.dont_write_bytecode = True
ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / 'tests/support/isa'))
from oracle_evidence import sha, record_node
BUILD = ROOT / 'build/regression'
STRUCTURE = Path(os.environ.get('ABCD_STRUCTURE', BUILD / 'abc_structure'))
SDK = Path('/Applications/DevEco-Studio.app/Contents/sdk/default/openharmony')
COMPILER = SDK / 'ets/build-tools/ets-loader/bin/ark/build-mac/bin/es2abc'
DISASM = SDK / 'toolchains/ark_disasm'
FIX = ROOT / 'tests/fixtures/isa/environment_renewal'
HARNESS = ROOT / 'tests/integration/environment_renewal.mjs'
CARRY_HARNESS = ROOT / 'tests/integration/environment_renewal_carry.mjs'
LATE_HARNESS = ROOT / 'tests/integration/environment_renewal_late.mjs'

def shorten_cleanup(abc, assembly):
 block = next(part for part in assembly.split('.function ') if re.match(r'[^\n]*#\*#run\(', part))
 position = int(re.search(r'code offset: 0x([a-f0-9]+)', block)[1], 16)
 data = bytearray(abc.read_bytes())
 def read(offset):
  value = shift = 0
  while True:
   byte = data[offset]
   offset += 1
   value |= (byte & 0x7f) << shift
   if byte < 0x80: return value, offset
   shift += 7
 # The four CodeData fields precede the bytes and the ordered TryBlock table.
 _, position = read(position)
 _, position = read(position)
 size, position = read(position)
 tries, position = read(position)
 assert tries
 begin, length_at = read(position + size)
 length, length_end = read(length_at)
 pc = lambda line: int(re.search(r'offset: 0x([a-f0-9]+)', line)[1], 16) - position
 assert begin == pc(re.search(r'^try_begin_label_0:\n([^\n]+)', block, re.M)[1])
 assert begin + length == pc(re.search(r'^try_end_label_0:\n([^\n]+)', block, re.M)[1])
 first_return = next(pc(line) for line in block.splitlines() if re.match(r'\s+return\s+#', line))
 # Model a compiler range ending at the early return. The still-throwing
 # loop body and its backedge stay in the original bytecode at the same PCs.
 shortened = first_return + 1 - begin
 assert 0 < shortened < length
 for offset in range(length_at, length_end):
  data[offset] = (shortened & 0x7f) | (0x80 if offset + 1 < length_end else 0)
  shortened >>= 7
 assert shortened == 0
 struct.pack_into('<I', data, 8, zlib.adler32(data[12:]))
 abc.write_bytes(data)

class EnvironmentRenewal(unittest.TestCase):
 def test_sources(self):
  manifest = json.loads((FIX / 'manifest.json').read_text())
  with tempfile.TemporaryDirectory() as temporary:
   for i, fixture in enumerate(manifest['fixtures']):
    with self.subTest(kind=fixture['kind']):
     abc, source = ROOT / fixture['path'], ROOT / fixture['source']
     self.assertEqual(sha(abc), fixture['sha256'])
     self.assertEqual(sha(source), fixture['source_sha256'])
     out = Path(temporary) / str(i)
     subprocess.run([STRUCTURE, abc, out, '--debug-artifacts', '--value-source', '--workers', '8'], check=True, capture_output=True)
     record = json.loads((out / 'manifest.json').read_text())['records'][-1]
     writable = fixture['kind'] in ('writable-capture', 'writable-update')
     late = fixture['kind'] == 'late-capture'
     self.assertEqual(record['source_status'], 0, record)
     self.assertTrue(record['source_complete'], record)
     emitted = out / record['source']
     if not writable and not late:
      self.assertNotIn('({});', emitted.read_text())
     subprocess.run(['node', '--check', emitted], check=True, capture_output=True)
     if writable:
      harness, inputs = CARRY_HARNESS, [fixture['kind'], emitted]
     elif late:
      harness, inputs = LATE_HARNESS, [source, emitted]
     else:
      harness, inputs = HARNESS, [source, emitted, fixture['kind']]
     observed = json.loads(subprocess.check_output(['node', harness, *inputs], text=True))
     self.assertGreaterEqual(observed['cases'], 20)
     if writable:
      self.assertEqual(observed['mutantsDetected'], 2 if fixture['kind'] == 'writable-update' else 1)
     record_node(abc, out, source, __file__, observed['cases'], STRUCTURE, dependencies=[harness])

 @unittest.skipUnless(COMPILER.is_file() and DISASM.is_file(), 'DevEco compiler and disassembler required')
 def test_caller_cleanup(self):
  loop = '''
    for (let i = 0; i < values.length; ++i) {
      if (keep(values[i])) return i;
      emit(() => i);
    }
  '''
  behavior = '''
    import assert from 'node:assert/strict';
    import {pathToFileURL} from 'node:url';
    const [original, emitted] = await Promise.all(process.argv.slice(1).map(p => import(pathToFileURL(p))));
    const error = {};
    function trace(run, stop, fault, iteration) {
      const events = [], saved = [];
      let reads = 0;
      const event = (kind, i) => {
        events.push([kind, i]);
        if (kind === fault && i === iteration) throw error;
      };
      const values = new Proxy([0, 1, 2, 3], {
        get(target, key) {
          if (key === 'length') event('length', reads++);
          else event('index', Number(key));
          return target[key];
        },
      });
      let result;
      try { result = run(values, i => { event('keep', i); return i === stop; }, scope => {
        saved.push(scope);
        event('emit', scope());
      }); } catch (caught) { assert.equal(caught, error); result = 'throw'; }
      return [result, events, saved.map(scope => scope())];
    }
    for (const stop of [-1, 0, 1, 2, 3])
      for (const fault of ['length', 'index', 'keep', 'emit', null])
        for (const i of [0, 1, 3, 4])
          assert.deepEqual(trace(emitted.run, stop, fault, i), trace(original.run, stop, fault, i));
  '''
  with tempfile.TemporaryDirectory() as temporary:
   directory = Path(temporary)
   for mode, body in [('caller', loop), ('user', 'try {'+loop+'} catch (error) { keep(error); }')]:
    source = directory / (mode+'.mjs')
    source.write_text('export function run(values, keep, emit) {' + body + 'return -1; }')
    for level in [0, 2]:
     with self.subTest(mode=mode, level=level):
      abc = directory / f'{mode}-{level}.abc'
      assembly = abc.with_suffix('.pa')
      subprocess.run([COMPILER, '--module', '--merge-abc', '--extension=js', '--target-api-version=18',
                      f'--opt-level={level}', f'--output={abc}', source], check=True, capture_output=True)
      subprocess.run([DISASM, '--verbose', abc, assembly], check=True, capture_output=True)
      shorten_cleanup(abc, assembly.read_text())
      out = directory / f'{mode}-{level}'
      subprocess.run([STRUCTURE, abc, out, '--debug-artifacts', '--value-source', '--workers', '8'], check=True, capture_output=True)
      record = next(r for r in json.loads((out / 'manifest.json').read_text())['records'] if r['source_status'] != 2)
      if mode == 'user':
       self.assertEqual(record['source_status'], 3, record)
       # The effectful outer catch already fails the earlier frame proof.
       self.assertEqual(record['source_failure']['causes'][-1],
                        {'domain': 'abcd::analysis::EnvironmentRenewalError', 'value': 9})
      else:
       self.assertEqual(record['source_status'], 0, record)
       subprocess.run(['node', '--input-type=module', '-e', behavior, source, out / record['source']], check=True)

if __name__ == '__main__': unittest.main()
