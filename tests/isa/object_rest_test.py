#!/usr/bin/env python3
# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0

"""V7 object-rest construction/guard proof; originals are evaluation-only."""
import sdk_tools
import json, os, subprocess, sys, tempfile, unittest
from pathlib import Path
from dataclasses import replace
from isa_paths import build_dir, tool
sys.dont_write_bytecode=True
ROOT=Path(__file__).resolve().parents[2]
sys.path[:0]=[str(ROOT/'tests/isa'),str(ROOT/'tests/support/isa'),str(ROOT/'tests/support/abc')]
from oracle_evidence import sha,record_node,round_trip
from native_frame_test import catalog,encode
from builder import Module,FunctionCode,Profile,Label,Instruction,build
BUILD = build_dir();FIX=ROOT/'tests/fixtures/isa/object_rest'
COMPILER = sdk_tools.COMPILER
DISASM = sdk_tools.DISASM
def export_fixture(abc, out):
 subprocess.run([tool(BUILD, "abcd"), abc, out, '--debug-artifacts', '--workers', '8'],
     check=True, capture_output=True)
 return next(row for row in json.loads((out/'manifest.json').read_text())['records']
     if row.get('source_status') != 2)
def specimen(name,profile,guard=True):
 c=catalog();op=lambda n,args=():encode(c[n],args)
 branch=lambda:Instruction(c['JEQZ_IMM8']['opcode'],target=Label(0),delta_width=1)
 pre=(op('LDNULL'),op('STRICTNOTEQ_IMM8_V8',(0,5)),branch(),op('LDUNDEFINED'),op('STRICTNOTEQ_IMM8_V8',(1,5)),branch()) if guard else ()
 body=pre+(op('LDUNDEFINED'),op('STA_V8',(0,)),op(name,(0,5,0)),op('RETURN'),Label(0),op('THROW_PATTERNNONCOERCIBLE_PREF_NONE'))
 return Module((op('DEFINEFUNC_IMM8_ID16_IMM8',(0,1,1)),op('STMODULEVAR_IMM8',(0,)),op('RETURNUNDEFINED')),profile=profile,functions=(FunctionCode('f',body,registers=2,arguments=4),),exports=('f',))
def dynamic_specimen(profile):
 c=catalog();op=lambda n,args=():encode(c[n],args)
 branch=lambda:Instruction(c['JEQZ_IMM8']['opcode'],target=Label(0),delta_width=1)
 body=(op('MOV_V8_V8',(0,11)),op('LDNULL'),op('STRICTNOTEQ_IMM8_V8',(0,0)),branch(),op('LDUNDEFINED'),op('STRICTNOTEQ_IMM8_V8',(1,0)),branch(),
       op('LDA_V8',(12,)),op('CALLARG0_IMM8',(2,)),op('STA_V8',(1,)),op('LDA_STR_ID16',(2,)),op('STA_V8',(2,)),op('LDA_V8',(1,)),op('ADD2_IMM8_V8',(3,2)),op('STA_V8',(3,)),
       op('LDA_V8',(3,)),op('LDOBJBYVALUE_IMM8_V8',(4,0)),op('STA_V8',(4,)),op('CREATEOBJECTWITHEXCLUDEDKEYS_IMM8_V8_V8',(0,0,3)),op('STA_V8',(5,)),
       op('CREATEEMPTYARRAY_IMM8',(6,)),op('STA_V8',(6,)),op('LDA_V8',(4,)),op('STOWNBYINDEX_IMM8_V8_IMM16',(7,6,0)),op('LDA_V8',(5,)),op('STOWNBYINDEX_IMM8_V8_IMM16',(9,6,1)),op('LDA_V8',(6,)),op('RETURN'),Label(0),op('THROW_PATTERNNONCOERCIBLE_PREF_NONE'))
 return Module((op('DEFINEFUNC_IMM8_ID16_IMM8',(0,1,2)),op('STMODULEVAR_IMM8',(0,)),op('RETURNUNDEFINED')),profile=profile,pool_strings=('',),functions=(FunctionCode('dynamic',body,registers=8,arguments=5),),exports=('dynamic',))
def probe(path):
 return [r for x in subprocess.check_output([tool(BUILD, "isa_coverage_probe"),path],text=True,stderr=subprocess.DEVNULL).splitlines() if (r:=json.loads(x))['type']=='instruction']
def generate():
 entries=[]
 for source_name,record_name in [('rest.js','isaRest'),('wide.js','isaRestWide')]:
  for mode,flags in [('default',[]),('o0',['--opt-level=0']),('o1',['--opt-level=1'])]:
   path=FIX/(source_name[:-3]+'-'+mode+'.abc');cmd=[str(COMPILER),'--module','--merge-abc','--extension=js','--record-name='+record_name,'--source-file='+source_name,*flags,'--output='+str(path.relative_to(ROOT)),str((FIX/source_name).relative_to(ROOT))];subprocess.run(cmd,check=True)
   entries.append(dict(path=path.name,sha256=sha(path),source=source_name,source_sha256=sha(FIX/source_name),origin='es2abc',command=cmd,opcodes=sorted({r['encoding']['opcode'] for r in probe(path)})))
 (FIX/'constructed.js').write_text('export function f(source){const {...rest}=source;return rest;}\n')
 for profile in [Profile.DYNAMIC1206,Profile.DYNAMIC2400]:
  for name in ['CREATEOBJECTWITHEXCLUDEDKEYS_IMM8_V8_V8','WIDE_CREATEOBJECTWITHEXCLUDEDKEYS_PREF_IMM16_V8_V8']:
   path=FIX/(name.lower()+'-'+profile.name.lower()+'.abc');path.write_bytes(build(specimen(name,profile))[0]);entries.append(dict(path=path.name,sha256=sha(path),source='constructed.js',source_sha256=sha(FIX/'constructed.js'),origin='constructed',profile=profile.name,kind=name,opcodes=[catalog()[name]['opcode']]))
 (FIX/'dynamic.js').write_text('export function dynamic(o,hook){if(o===null||o===undefined)throw({}=null);const key=""+hook();const {[key]:value,...rest}=o;return [value,rest];}\n')
 for profile in [Profile.DYNAMIC1206,Profile.DYNAMIC2400]:
  path=FIX/('dynamic-'+profile.name.lower()+'.abc');path.write_bytes(build(dynamic_specimen(profile))[0]);entries.append(dict(path=path.name,sha256=sha(path),source='dynamic.js',source_sha256=sha(FIX/'dynamic.js'),origin='constructed',profile=profile.name,kind='dynamic',opcodes=[catalog()['CREATEOBJECTWITHEXCLUDEDKEYS_IMM8_V8_V8']['opcode']]))
 (FIX/'manifest.json').write_text(json.dumps(dict(compiler_sha256=sha(COMPILER),disassembler_sha256=sha(DISASM),fixtures=entries),indent=2)+'\n')
 p=ROOT/'tests/isa/coverage_manifest.json';d=json.loads(p.read_text());prefix='tests/fixtures/isa/object_rest/';d['fixtures']=[e for e in d['fixtures'] if not e['path'].startswith(prefix)]
 for e in entries:d['fixtures'].append(dict(path=prefix+e['path'],sha256=e['sha256'],opcodes=e['opcodes'],classification='Unmeasured',oracles={},note='V7 object-rest Set and Proxy-unwrap differences; promotion requires occurrence evidence.'))
 d['oracle_producers']=[e for e in d['oracle_producers'] if e['test']!='isa_object_rest_source_test'];d['oracle_producers'].append(dict(test='isa_object_rest_source_test',producer='tests/isa/object_rest_test.py'));p.write_text(json.dumps(d,indent=2)+'\n')
class ObjectRest(unittest.TestCase):
 @sdk_tools.requires(sdk_tools.PINNED_COMPILER, sdk_tools.PINNED_DISASM)
 def test_complete_oracles(self):
  registry=json.loads((FIX/'manifest.json').read_text());self.assertEqual(sha(sdk_tools.PINNED_COMPILER),registry['compiler_sha256']);self.assertEqual(sha(sdk_tools.PINNED_DISASM),registry['disassembler_sha256'])
  with tempfile.TemporaryDirectory() as d:
   root=Path(d)
   for i,e in enumerate(registry['fixtures']):
    with self.subTest(fixture=e['path']):
     abc=FIX/e['path'];source=FIX/e['source'];self.assertEqual(sha(abc),e['sha256']);self.assertEqual(sha(source),e['source_sha256'])
     if e['origin']=='constructed':self.assertEqual(build(dynamic_specimen(Profile[e['profile']]) if e['kind']=='dynamic' else specimen(e['kind'],Profile[e['profile']]))[0],abc.read_bytes())
     else:
      command=sdk_tools.compile_command(sdk_tools.PINNED_COMPILER, e['command'], root / 'compiled.abc');subprocess.run(command,check=True,cwd=ROOT);self.assertEqual(sha(root/'compiled.abc'),e['sha256'])
     subprocess.run([sdk_tools.PINNED_DISASM,abc,root/'decoded.pa'],check=True,capture_output=True)
     hits=[r for r in probe(abc) if r['encoding']['opcode'] in e['opcodes']];self.assertTrue(hits);self.assertTrue(all(r['lift']['status']=='ok' for r in hits))
     out=root/str(i);record=export_fixture(abc, out);self.assertEqual(record['source_status'],0,record)
     emitted=out/record['source'];self.assertIn('...',emitted.read_text());subprocess.run(['node','--check',emitted],check=True,capture_output=True)
     result=json.loads(subprocess.check_output(['node',ROOT/'tests/integration/isa_object_rest.mjs',source,emitted],text=True))
     if e.get('kind')=='dynamic':
      trip=root/(str(i)+'-trip');trip.mkdir();round_trip(trip,abc,out,emitted,tool(BUILD, "abcd"),tool(BUILD, "isa_coverage_probe"));self.assertTrue((trip/'recompiled.abc').exists());recert=root/(str(i)+'-recert');again=export_fixture(trip/'recompiled.abc', recert);self.assertEqual(again['source_status'],0,again);subprocess.run(['node',ROOT/'tests/integration/isa_object_rest.mjs',source,recert/again['source']],check=True,capture_output=True);default_abc=trip/'default.abc';subprocess.run([sdk_tools.PINNED_COMPILER,'--module','--merge-abc','--extension=js','--record-name=isaOracle','--source-file=input.js','--output='+str(default_abc),trip/'input.js'],check=True,capture_output=True);default_recert=root/(str(i)+'-default-recert');default_record=export_fixture(default_abc, default_recert);self.assertEqual(default_record['source_status'],0,default_record);subprocess.run(['node',ROOT/'tests/integration/isa_object_rest.mjs',source,default_recert/default_record['source']],check=True,capture_output=True)
     record_node(abc,out,source,__file__,result['cases'],tool(BUILD, "abcd"),exclusions=['V7 rest uses Set instead of CreateDataProperty and unwraps Proxy sources before copying. Node compares the two native sources; these two Ark observations are excluded.'])
 @sdk_tools.requires(sdk_tools.COMPILER)
 def test_scale_source(self):
  with tempfile.TemporaryDirectory() as d:
   root=Path(d)
   for count in [200,201,400,800]:
    keys=[f'k{i}' for i in range(count)];source=root/f'scale{count}.js';source.write_text('export function wide(o){const {'+','.join(keys)+',...rest}=o;return [rest,'+','.join(keys)+'];}\n');abc=root/f'{count}.abc';subprocess.run([sdk_tools.COMPILER,'--module','--merge-abc',source,'--output='+str(abc)],check=True,capture_output=True)
    out=root/str(count);record=export_fixture(abc, out);self.assertEqual(record['source_status'],0,record)
    subprocess.run(['node','--check',out/record['source']],check=True,capture_output=True);subprocess.run(['node',ROOT/'tests/integration/isa_object_rest.mjs',source,out/record['source']],check=True,capture_output=True)
 @sdk_tools.requires(sdk_tools.COMPILER)
 def test_discarded_pattern_values(self):
  with tempfile.TemporaryDirectory() as d:
   root=Path(d);source=root/'discarded.js'
   source.write_text("""
export function discarded(input) {
  const {first, second, ...rest} = input;
  return rest;
}
export function mixed(input) {
  const {first, second, ...rest} = input;
  return [second, rest];
}
export function noResult(input) {
  const {first, second, ...rest} = input;
  return 1;
}
""")
   for api in [12,18]:
    for level in [0, 1, 2]:
     with self.subTest(api=api,level=level):
      out=root/f'api{api}-O{level}';abc=out.with_suffix('.abc')
      subprocess.run([sdk_tools.COMPILER,'--module','--merge-abc','--extension=js',
          f'--target-api-version={api}',f'--opt-level={level}',f'--output={abc}',source],check=True)
      record = export_fixture(abc, out)
      self.assertEqual(record['source_status'],0,record)
      subprocess.run(['node',ROOT/'tests/integration/isa_object_rest.mjs',source,out/record['source']],check=True)
 @sdk_tools.requires(sdk_tools.COMPILER)
 def test_default_values_and_phi_inputs(self):
  with tempfile.TemporaryDirectory() as d:
   root = Path(d)
   source = root / 'defaults.js'
   source.write_text('''
export function defaults(o) {
  const {first = true, ...rest} = o;
  return [first, rest];
}
export function twoDefaults(o) {
  const {first = 7, second = 9, ...rest} = o;
  return [first, second, rest];
}
export function afterRest(o) {
  const {first, ...rest} = o;
  return [first === undefined ? 7 : first, rest];
}
export function loop(o) {
  let count = 0;
  for (let i = 0; i < 2; ++i) {
    const {first = 7, ...rest} = o;
    count += first + rest.tail;
  }
  return count;
}
''')
   effectful = root / 'effectful.js'
   effectful.write_text('''
export function defaults(o, effect) {
  const {first = effect(), ...rest} = o;
  return [first, rest];
}
''')
   handler = root / 'handler.js'
   handler.write_text('''
export function run(o) {
  let saved = 1;
  try {
    const {first = (saved = 7), ...rest} = o;
    return [first, rest];
  } catch (error) {
    return saved;
  }
}
''')
   for api in [12, 18]:
    for level in [0, 1, 2]:
     published = {}
     for input_path in [source, effectful, handler]:
      with self.subTest(api=api, level=level, source=input_path.name):
       out = root / f'{input_path.stem}-{api}-O{level}'
       abc = out.with_suffix('.abc')
       subprocess.run([sdk_tools.COMPILER, '--module', '--merge-abc', '--extension=js',
           f'--target-api-version={api}', f'--opt-level={level}', f'--output={abc}', input_path], check=True)
       record = export_fixture(abc, out)
       if input_path == handler:
        self.assertNotEqual(record['source_status'], 0, record)
       else:
        self.assertEqual(record['source_status'], 0, record)
        published[input_path] = out/record['source']
     if source in published and effectful in published:
      subprocess.run(['node', ROOT/'tests/integration/isa_object_rest.mjs', source,
          published[source], effectful, handler, published[effectful]], check=True)
 @sdk_tools.requires(sdk_tools.COMPILER)
 def test_parameter_key(self):
  with tempfile.TemporaryDirectory() as d:
   root=Path(d)
   js=root/'unsaved-key.js';js.write_text('export function f(o,k){const {[k]:v,...rest}=o;return [v,rest];}')
   abc=root/'unsaved-key.abc';subprocess.run([sdk_tools.COMPILER,'--module','--merge-abc',js,'--output='+str(abc)],check=True,capture_output=True)
   record=export_fixture(abc,root/'unsaved-key')
   self.assertEqual(record['source_status'],0,record)
   self.assertIn('selectRestKey', (root/'unsaved-key'/record['source']).read_text())
 def test_refusals(self):
  with tempfile.TemporaryDirectory() as d:
   root=Path(d)
   for profile in [Profile.DYNAMIC1206,Profile.DYNAMIC2400]:
    abc=root/('unguarded-'+profile.name+'.abc');abc.write_bytes(build(specimen('CREATEOBJECTWITHEXCLUDEDKEYS_IMM8_V8_V8',profile,False))[0]);out=root/('unguarded-'+profile.name);record=export_fixture(abc, out);self.assertNotEqual(record['source_status'],0)


def verify_ark_keys(oracle):
    harness = """
const rows = [];
for (const mode of modes) {
  for (const fault of faults) {
    const sentinel = {};
    const log = [];
    const mark = (event, value) => { log.push(event); if (event === fault) throw sentinel; return value; };
    const symbol = Symbol('entry');
    const objectKey = {[Symbol.toPrimitive]() { return mark('coerce', mode === 'repeat' ? 'b' : 'a'); }};
    const pair = mode === 'symbol' ? [symbol, symbol] : mode === 'number' ? [1, 'b'] :
        (mode === 'object' || mode === 'repeat') ? [objectKey, objectKey] : mode === 'undefined' ? [undefined, 'b'] :
        mode === 'same' ? ['a', 'a'] : ['a', 'b'];
    let reads = 0;
    let bReads = 0;
    const key = {
      get name() { const value = pair[reads++]; return mark('key' + reads, value); },
      make() { if (this !== key) throw 'receiver'; return this.name; }
    };
    const source = {
      get key() { return mark('excluded', 55); },
      get a() { return mark('get:a', 11); },
      get b() { return mark(++bReads === 1 ? 'get:b' : 'get:b-again', 22); },
      get '01'() { return mark('get:01', 33); },
      get [symbol]() { return mark('get:s', 44); }
    };
    globalThis.selectRestKey0 = key;
    try {
      const [value, rest] = globalThis.abcdOracleConstructor(mode === 'null-source' ? null : source, parameter ? pair[1] : key);
      if (rest.caught) rows.push([mode, fault, log, value === sentinel ? 'sentinel' : value.name || value]);
      else rows.push([mode, fault, log, value, Object.keys(rest), rest[symbol]]);
    } catch (error) {
      rows.push([mode, fault, log, error === sentinel ? 'sentinel' : error.name || error]);
    }
  }
}
globalThis.abcdOracleTrace = JSON.stringify(rows);
"""
    with tempfile.TemporaryDirectory() as directory:
        root = Path(directory)

        def compile_source(source, output, optimization, extension, module=True):
            options = ['--module', '--merge-abc', '--record-name=fixture'] if module else []
            subprocess.run([COMPILER, *options, f'--extension={extension}', '--target-api-version=24',
                            f'--opt-level={optimization}', f'--output={output}', source],
                           check=True, capture_output=True)

        modes = ['different', 'same', 'symbol', 'number', 'undefined', 'null-source']
        faults = ['', 'key1', 'key2', 'get:a', 'get:b', 'get:b-again', 'get:s', 'coerce']
        scenarios = [(modes, faults)]
        # After earlier invocations, Previewer shows different counts of
        # object coercions even between O0 and O2 of the reference source.
        # Run each object probe on a fresh VM and compare its complete trace.
        for fault in ('', 'get:b', 'get:s', 'coerce'):
            scenarios.append((['object'], [fault]))
        for fault in ('', 'get:a', 'get:b-again', 'coerce'):
            scenarios.append((['repeat'], [fault]))
        drivers = {False: [], True: []}
        for parameter in drivers:
            for index, (modes, faults) in enumerate(scenarios):
                driver = root / f'trace{parameter}-{index}.js'
                driver.write_text(f'const parameter = {json.dumps(parameter)}; const modes = {json.dumps(modes)};\nconst faults = {json.dumps(faults)};\n' + harness)
                trace_abc = driver.with_suffix('.abc')
                compile_source(driver, trace_abc, 2, 'js', module=False)
                drivers[parameter].append(trace_abc)

        def trace(abc, parameter):
            rows = []
            for driver in drivers[parameter]:
                invocation = subprocess.run([oracle, driver, abc, 'fixture', 'bind'],
                                            check=True, capture_output=True, text=True, timeout=20)
                marker = 'ABCD-ARK-TRACE '
                line = next(line for line in invocation.stdout.splitlines() if line.startswith(marker))
                rows.extend(json.loads(line[len(marker):]))
            return rows

        count = 0
        cases = [
            ('parameter', 'key', False),
            ('caught-parameter', 'key', True),
            ('member', 'key.name', False),
            ('call', 'key.make()', False),
            ('protected', 'key.name', True),
            ('reserved-name', 'selectRestKey0.name', True),
        ]
        for name, key, protected in cases:
            source = root / 'bind.js'
            body = (f'const {{[{key}]: value, ...rest}} = source;\n'
                    'return [value, rest];\n')
            if protected:
                body = 'try {\n' + body + '} catch (error) { return [error, {caught: true}]; }\n'
            source.write_text('export function bind(source, key) {\n' + body + '}\n')
            for original_level in (0, 1, 2):
                abc = root / 'bind.abc'
                compile_source(source, abc, original_level, 'js')
                expected = trace(abc, key == 'key')
                if key == 'key':
                    # Ark excludes the identifier spelling and reads with its runtime value.
                    assert expected[0][2][0] == 'get:b', expected[0]
                    assert 'excluded' not in expected[0][2], expected[0]
                else:
                    assert expected[0][2][:3] == ['key1', 'key2', 'get:b'], expected[0]
                out = root / f'{name}-{original_level}'
                record = export_fixture(abc, out)
                assert record['source_status'] == 0, record
                emitted = out / record['source']
                assert emitted.suffix == '.ets', emitted
                if name == 'reserved-name':
                    assert 'let selectRestKey0 =' not in emitted.read_text()
                for roundtrip_level in (0, 1, 2):
                    compiled = root / 'roundtrip.abc'
                    compile_source(emitted, compiled, roundtrip_level, 'ts')
                    actual = trace(compiled, key == 'key')
                    assert len(actual) == len(expected), (key, original_level, roundtrip_level)
                    for original, recovered in zip(expected, actual):
                        assert recovered == original, (name, original_level, roundtrip_level, original, recovered)
                    count += len(actual)
        print(f'{count} Ark object-rest behavior comparisons')

if __name__=='__main__':
 if '--generate' in sys.argv:generate()
 elif '--ark-oracle' in sys.argv:verify_ark_keys(Path(sys.argv[sys.argv.index('--ark-oracle')+1]))
 else:sdk_tools.main()
