#!/usr/bin/env python3
# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0

"""array destructuring patterns (certified GETITERATOR protocol folding), with a Node oracle."""
import json,os,subprocess,sys,tempfile,unittest
from pathlib import Path
from isa_paths import build_dir, tool
sys.dont_write_bytecode=True
ROOT=Path(__file__).resolve().parents[2];sys.path.insert(0,str(ROOT/'tests/support/isa'))
from oracle_evidence import sha,record_node
ABC_STRUCTURE=Path(os.environ.get('ABCD_STRUCTURE',tool(build_dir(), "abcd")))
FIX=ROOT/'tests/fixtures/isa/array_patterns'
HARNESS=ROOT/'tests/integration/array_patterns.mjs'
LOOP_HARNESS=ROOT/'tests/integration/array_pattern_iterator_loop.mjs'
CAPTURE_HARNESS=ROOT/'tests/integration/array_pattern_captured.mjs'
PARAMETER_HARNESS=ROOT/'tests/integration/array_pattern_parameters.mjs'
JOIN_HARNESS=ROOT/'tests/integration/array_pattern_close_join.mjs'
MEMBER_HARNESS=ROOT/'tests/integration/array_pattern_member_targets.mjs'
COMPILER=Path('/Applications/DevEco-Studio.app/Contents/sdk/default/openharmony/'
              'ets/build-tools/ets-loader/bin/ark/build-mac/bin/es2abc')
class ArrayPatterns(unittest.TestCase):
 def test_sources(self):
  manifest=json.loads((FIX/'manifest.json').read_text())
  with tempfile.TemporaryDirectory() as d:
   root=Path(d)
   for i,e in enumerate(manifest['fixtures']):
    abc=ROOT/e['path'];source=ROOT/e['source'];self.assertEqual(sha(abc),e['sha256']);self.assertEqual(sha(source),e['source_sha256'])
    out=root/str(i);subprocess.run([ABC_STRUCTURE,abc,out,'--value-source','--language-source','--debug-artifacts'],check=True,capture_output=True)
    record=json.loads((out/'manifest.json').read_text())['records'][-1];self.assertEqual(record['source_status'],0,record)
    emitted=out/record['source'];text=emitted.read_text()
    subprocess.run(['node','--check',emitted],check=True,capture_output=True)
    self.assertIn('const [',text);self.assertIn('discardedElement0_',text);self.assertNotIn('Symbol.iterator',text)
    self.assertIn('{ let discardedElement0_',text);self.assertNotIn(', ,',text)
    observed=json.loads(subprocess.check_output(['node',HARNESS,source,emitted],text=True))
    self.assertGreaterEqual(observed['cases'],139)
    record_node(abc,out,source,__file__,observed['cases'],ABC_STRUCTURE,dependencies=[HARNESS])

 def test_optimized_iterator_loop(self):
  manifest=json.loads((FIX/'manifest.json').read_text())
  for fixture in manifest['optimized_loop']:
   with self.subTest(fixture=fixture['path']):
    self.check_iterator_loop(fixture, 1152)

 def test_async_iterator_loop(self):
  manifest=json.loads((FIX/'manifest.json').read_text())
  for fixture in manifest['async_loop']:
   with self.subTest(fixture=fixture['path']):
    self.check_iterator_loop(fixture, 1344, '--async')

 def test_projected_iterator_loop(self):
  manifest=json.loads((FIX/'manifest.json').read_text())
  for fixture in manifest['projected_loop']:
   with self.subTest(fixture=fixture['path']):
    self.check_iterator_loop(fixture, 1728, '--projected')

 def test_captured_targets(self):
  for fixture in json.loads((FIX/'manifest.json').read_text())['captured']:
   with self.subTest(fixture=fixture['path']):
    self.check_captured_targets(fixture)

 def check_captured_targets(self, fixture):
  abc,source=(ROOT/fixture[key] for key in ('path','source'))
  self.assertEqual(sha(abc),fixture['sha256'])
  self.assertEqual(sha(source),fixture['source_sha256'])
  with tempfile.TemporaryDirectory() as directory:
   out=Path(directory)/'recovered'
   subprocess.run([ABC_STRUCTURE,abc,out,'--debug-artifacts'],check=True,capture_output=True)
   record=json.loads((out/'manifest.json').read_text())['records'][-1]
   self.assertEqual(record['source_status'],0,record)
   emitted=out/record['source']
   subprocess.run(['node','--check',emitted],check=True,capture_output=True)
   observed=json.loads(subprocess.check_output(['node',CAPTURE_HARNESS,source,emitted],text=True))
   self.assertEqual(observed['cases'],98)
   record_node(abc,out,source,__file__,observed['cases'],ABC_STRUCTURE,dependencies=[CAPTURE_HARNESS])

 @unittest.skipUnless(COMPILER.is_file(), 'DevEco compiler required')
 def test_interleaved_exception_saves(self):
  fixtures = {
   'sync': '''export function run(o) {
     let state = 0;
     try { state = o.begin(); const [a, b] = o.values(); return o.finish(a, b); }
     catch (error) { return o.caught(state, error); }
   }''',
   'async': '''export async function run(o) {
     let state = 0;
     try { state = await o.begin(); const [a, b] = o.values(); return o.finish(a, b); }
     catch (error) { return o.caught(state, error); }
   }''',
   'changed': '''export async function run(o) {
     let state = 0, b;
     try { const source = await o.begin(); [state, b] = source; return o.finish(state, b); }
     catch (error) { return o.caught(state, error); }
   }''',
  }
  behavior = '''
    import assert from 'node:assert/strict';
    import {pathToFileURL} from 'node:url';
    const [source, emitted, mode] = process.argv.slice(1);
    const original = (await import(pathToFileURL(source))).run;
    const recovered = emitted === '-' ? null : (await import(pathToFileURL(emitted))).run;
    async function trace(run, count, fault) {
      const events = [], error = {}, initial = {};
      const value = x => x === initial ? 'initialized' : x;
      const step = name => { events.push(name); if (name === fault) throw error; };
      let next = 0;
      const input = { [Symbol.iterator]() {
        step('iterator');
        return {
          get next() {
            step('get next');
            return () => {
              const at = next++;
              step('next ' + at);
              return {
                get done() { step('done ' + at); return at >= count; },
                get value() { step('value ' + at); return at === 0 ? 42 : undefined; },
              };
            };
          },
          get return() { step('get return'); return () => { step('return'); return {}; }; },
        };
      } };
      const o = {
        begin() {
          if (mode === 'async' && fault === 'begin') return Promise.reject(error);
          step('begin');
          return mode === 'changed' ? input : initial;
        },
        values() { step('values'); return input; },
        finish(a, b) { step('finish'); return [a, b]; },
        caught(state, failure) { assert.equal(failure, error); return ['caught', value(state)]; },
      };
      return [await run(o), events];
    }
    if (mode === 'changed') {
      assert.deepEqual((await trace(original, 2, 'next 0'))[0], ['caught', 0]);
      assert.deepEqual((await trace(original, 2, 'next 1'))[0], ['caught', 42]);
    }
    if (recovered) for (const n of [0, 1, 2, 3]) {
      for (const fault of [null, 'begin', 'values', 'iterator', 'get next', 'next 0', 'next 1',
        'done 0', 'done 1', 'value 0', 'value 1', 'get return', 'return', 'finish']) {
        assert.deepEqual(await trace(recovered, n, fault), await trace(original, n, fault));
      }
    }
  '''
  for name, body in fixtures.items():
   for level in (0, 1, 2):
    with self.subTest(target=name, level=level), tempfile.TemporaryDirectory() as directory:
     root = Path(directory)
     source, abc, out = root/'entry.mjs', root/'entry.abc', root/'recovered'
     source.write_text(body)
     subprocess.run([COMPILER, '--module', '--merge-abc', '--extension=js', '--target-api-version=18',
                     f'--opt-level={level}', f'--output={abc}', source], check=True, capture_output=True)
     subprocess.run([ABC_STRUCTURE, abc, out, '--debug-artifacts', '--workers', '8'], check=True, capture_output=True)
     rows = json.loads((out/'manifest.json').read_text())['records']
     record = next(row for row in rows if row['source_status'] not in (2, 4))
     emitted = out/record['source'] if record['source_complete'] else '-'
     if name != 'changed':
      self.assertTrue(record['source_complete'], record)
     if emitted != '-':
      self.assertRegex(emitted.read_text(), r'\[[^\]\n]+, [^\]\n]+\] = ')
     subprocess.run(['node', '--input-type=module', '-e', behavior, source, emitted, name], check=True)

 def test_parameter_targets(self):
  for fixture in json.loads((FIX/'manifest.json').read_text())['parameters']:
   with self.subTest(fixture=fixture['path']), tempfile.TemporaryDirectory() as directory:
    abc,source=(ROOT/fixture[key] for key in ('path','source'))
    self.assertEqual(sha(abc),fixture['sha256'])
    self.assertEqual(sha(source),fixture['source_sha256'])
    out=Path(directory)/'recovered'
    subprocess.run([ABC_STRUCTURE,abc,out,'--debug-artifacts'],check=True,capture_output=True)
    record=json.loads((out/'manifest.json').read_text())['records'][-1]
    self.assertEqual(record['source_status'],0,record)
    emitted=out/record['source']
    subprocess.run(['node','--check',emitted],check=True,capture_output=True)
    observed=json.loads(subprocess.check_output(['node',PARAMETER_HARNESS,source,emitted],text=True))
    self.assertEqual(observed['cases'],180)
    record_node(abc,out,source,__file__,observed['cases'],ABC_STRUCTURE,dependencies=[PARAMETER_HARNESS])

 @unittest.skipUnless(COMPILER.is_file(), 'DevEco compiler required')
 def test_shared_close_continuation(self):
  bodies = {
   'local': ('let a,b,c; if (xs.length > 2) { [a,b,c] = xs; } else { [a,b] = xs; }'
             ' out.a=a; out.b=b; out.c=c; return out;'),
   'parameter': 'if (key) { [key,out] = xs; } else { [out] = xs; } return [key,out];',
   'separate_arm': ('let a=4,b=5; if (key>1) { [a,b]=xs; } else if (key) { a=xs.length; b=key; }'
                    ' return [a,b];'),
   'separate_getters': ('let a=4,b=5; if (key>1) { [a,b]=xs; } else if (key) { a=xs.length; b=xs.length; }'
                        ' return a+b;'),
  }
  for name, body in bodies.items():
   for level in (0, 1, 2):
    with self.subTest(target=name, level=level), tempfile.TemporaryDirectory() as directory:
     root = Path(directory)
     source = root/'entry.mjs'
     source.write_text(f'export function run(xs,out,key) {{ {body} }}\n')
     abc = root/'entry.abc'
     subprocess.run([COMPILER, '--module', '--merge-abc', '--extension=js', '--target-api-version=18',
                     f'--opt-level={level}', f'--output={abc}', source], check=True, capture_output=True)
     out = root/'recovered'
     subprocess.run([ABC_STRUCTURE, abc, out, '--debug-artifacts', '--workers', '8'], check=True, capture_output=True)
     record = json.loads((out/'manifest.json').read_text())['records'][-1]
     self.assertEqual(record['source_status'], 0, record.get('source_failure'))
     emitted = out/record['source']
     observed = json.loads(subprocess.check_output(['node', JOIN_HARNESS, source, emitted], text=True))
     self.assertEqual(observed['cases'], 324)

 @unittest.skipUnless(COMPILER.is_file(), 'DevEco compiler required')
 def test_member_targets(self):
  targets = {'named': 'out.a, out.b, out.c', 'computed': 'out[a], out[b], out[c]',
             'effectful': 'out[a()], out[b], out[c]',
             'rebind': 'out[(out = b, a())], out[b], out[c]'}
  for kind, target in targets.items():
   for level in (0, 1, 2):
    with self.subTest(kind=kind, level=level), tempfile.TemporaryDirectory() as directory:
     root = Path(directory)
     source = root/'entry.mjs'
     source.write_text(f'export function run(xs,out,a,b,c) {{ [{target}] = xs; return out; }}\n')
     abc = root/'entry.abc'
     subprocess.run([COMPILER, '--module', '--merge-abc', '--extension=js', '--target-api-version=18',
                     f'--opt-level={level}', f'--output={abc}', source], check=True, capture_output=True)
     out = root/'recovered'
     subprocess.run([ABC_STRUCTURE, abc, out, '--debug-artifacts', '--workers', '8'], check=True, capture_output=True)
     record = json.loads((out/'manifest.json').read_text())['records'][-1]
     self.assertEqual(record['source_status'], 0, record.get('source_failure', record.get('source_causes')))
     emitted = out/record['source']
     observed = json.loads(subprocess.check_output(['node', MEMBER_HARNESS, source, emitted], text=True))
     self.assertEqual(observed['cases'], 720)

 def check_iterator_loop(self, fixture, cases, *options):
  abc,source=(ROOT/fixture[key] for key in ('path','source'))
  self.assertEqual(sha(abc),fixture['sha256'])
  self.assertEqual(sha(source),fixture['source_sha256'])
  with tempfile.TemporaryDirectory() as directory:
   out=Path(directory)/'recovered'
   subprocess.run([ABC_STRUCTURE,abc,out,'--value-source','--language-source','--debug-artifacts'],check=True,capture_output=True)
   record=json.loads((out/'manifest.json').read_text())['records'][-1]
   self.assertEqual(record['source_status'],0,record)
   emitted=out/record['source']
   subprocess.run(['node','--check',emitted],check=True,capture_output=True)
   self.assertIn('for (',emitted.read_text())
   self.assertIn('] = ',emitted.read_text())
   observed=json.loads(subprocess.check_output(['node',LOOP_HARNESS,source,emitted,*options],text=True))
   self.assertEqual(observed['cases'],cases)
   record_node(abc,out,source,__file__,observed['cases'],ABC_STRUCTURE,dependencies=[LOOP_HARNESS])
if __name__=='__main__':unittest.main()
