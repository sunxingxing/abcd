#!/usr/bin/env python3
# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0

"""Native static initialization: real ABC, exporter, Node and SDK evidence.

Approximate outputs are excluded from exact coverage. Disassembly differences are
retained verbatim.
"""
import difflib
import importlib.util
import json
from pathlib import Path
import re
import subprocess
import sys
import tempfile

sys.dont_write_bytecode = True
sys.path.insert(0,str(Path(__file__).resolve().parents[1]/'support/isa'))
from oracle_evidence import record_node

engine, fixtures, directory = sys.argv[1:]
fixtures = Path(fixtures).resolve()
root = Path(directory).resolve()
root.mkdir(parents=True, exist_ok=True)
root = Path(tempfile.mkdtemp(prefix='run-', dir=root))
sys.dont_write_bytecode = True
spec = importlib.util.spec_from_file_location('grouping', Path(__file__).parents[1]/'tools/grouping_bytecode.py')
sdk = importlib.util.module_from_spec(spec)
spec.loader.exec_module(sdk)
private_handlers = {'private_handler', 'private_receiver_handler', 'private_brand_handler'}
class_keys = {'class_key_value', 'class_key_method'}
static_private_members = {'private_static_check', 'private_static_access'}
published = static_private_members | class_keys | private_handlers | {'private_receiver', 'installed_accessors', 'inner_outer', 'reentry', 'outer_reassigned', 'instance_base', 'instance_defaults',
             'instance_derived', 'mixed_owners', 'public_tdz', 'static_block', 'relocated_static'}
approximate = {'computed', 'computed_pair', 'computed_derived'}
refusals = {
    'class_key_effect': [('abcd::source::EvaluationError', 2), ('abcd::source::EvaluationObligation', 0),
                         ('abcd::source::LiteralError', 10), ('abcd::source::EvaluationInputCheck', 5)],
    'private_static_handler': [('abcd::source::PhasedMethodError', 0), ('abcd::analysis::SemanticError', 9)],
    'computed_shadow': [],
    'instance_effectful_default': [('abcd::source::InstanceInitializationError', 0)],
}
runner = r'''
import {pathToFileURL} from 'node:url';
const mode=process.argv[2], log=[];
Object.defineProperty(globalThis,'event',{configurable:true,get(){
  log.push('event-get');if(mode==='event-get-throw')throw new SyntaxError('event-get');
  return value => {log.push(value);if(mode==='event-throw')throw new RangeError('event');return value;};
}});
Object.defineProperty(globalThis,'seed',{configurable:true,get(){
  log.push('seed-get');if(mode==='seed-get-throw')throw new SyntaxError('seed-get');
  return () => {log.push('seed');if(mode==='seed-throw')throw new TypeError('seed');
    if(mode==='replace-map')globalThis.Map=class {constructor(){log.push('wrong-map');}};
    return [['a',7]];};
}});
globalThis.peek = read => {log.push('peek');return read();};
globalThis.values = {
  [Symbol.iterator]() {
    log.push('iterator');
    let index = 0;
    return {
      next() {
        log.push('next-' + index);
        if (mode === 'iterator-next-throw' && index === 1) throw new TypeError('next');
        return {value: ++index * 7, done: mode === 'iterator-short' && index === 2};
      },
      return() {
        log.push('close');
        if (mode === 'iterator-close-throw') throw new RangeError('close');
        return {};
      }
    };
  }
};
if(mode==='map-throw')globalThis.Map=class {constructor(){log.push('map');throw new SyntaxError('map');}};
if(mode==='setter')Object.defineProperty(Function.prototype,'more',{configurable:true,set(){log.push('inherited-set');}});
const fieldKey = mode==='symbol' ? Symbol('key') : mode==='proto' ? '__proto__' : mode==='index' ? 9 : 'label';
globalThis.key = (part='instance') => {
  log.push('key-' + part);
  return {[Symbol.toPrimitive](hint) {
    log.push(part + '-' + hint);
    if(mode==='key-throw' || (mode==='second-throw' && part==='static')) throw new RangeError();
    return fieldKey;
  }};
};
let result;
try {
  const module=await import(pathToFileURL(process.argv[1]));
  const C=module.originalClass || module.C || module.create(globalThis.key);
  const c=new C();
  result={name:C.name,length:C.length,value:c.value,x:C.x===C?'self':C.x,
    y:C.y,read:C.read?C.read()===C:undefined,
    more:C.more,context:C.context?[...C.context]:undefined,
    publicValue:module.originalClass?module.C:undefined,keys:Object.keys(C),descriptor:Object.getOwnPropertyDescriptor(C,'x')};
  if(log.includes('key-instance')) {
    const second=new C();
    result.fields=[c,second,C].map(target=>Object.getOwnPropertyDescriptor(target,fieldKey));
    result.prototype=Object.getPrototypeOf(c)===C.prototype;
  }
  if(result.descriptor && result.descriptor.value===C)result.descriptor.value='self';
  if (C.contains) {
    const other = Object.create(C.prototype);
    result.brand = [C.contains(c), C.contains(other), C.contains(C)];
    try { C.contains(null); } catch (error) { result.invalid = error.name; }
    if (C.inspect) {
      result.amount = C.inspect(c);
      try { C.inspect(other); } catch (error) { result.foreign = error.name; }
    }
  }
  if(module.Before) {result.before=module.Before.x;result.previous=module.previous;}
  if('read' in c){c.value=8;result.after=c.read();}
  if(module.Early && module.Access){
    const early=new module.Early(), later=new module.Access();
    result.otherOwners={before:early.owner===module.Early,after:later.owner===module.Access,
      initialized:later.initialized,getter:typeof Object.getOwnPropertyDescriptor(module.Access.prototype,'owner').get};
  }
} catch(e){result={error:e.constructor.name};}
console.log(JSON.stringify({result,log}));
'''
class_key_runner = r'''
import {pathToFileURL} from 'node:url';
const mode=process.argv[2], log=[];
const fieldKey = mode==='symbol' ? Symbol('key') : mode==='proto' ? '__proto__' : mode==='index' ? 9 : 'label';
let result;
try {
    const module=await import(pathToFileURL(process.argv[1]));
    const key = mode==='primitive' ? fieldKey : {[Symbol.toPrimitive](hint) {
      log.push(hint);
      if (mode==='key-throw') throw new RangeError();
      return fieldKey;
    }};
    const object = module.create(key);
    const C = object[fieldKey];
    result = [Reflect.ownKeys(object).length, C.name, new C().read?.(),
              Object.getPrototypeOf(object)===Object.prototype, C!==module.create(key)[fieldKey]];
} catch(e){result={error:e.constructor.name};}
console.log(JSON.stringify({result,log}));
'''
report = {'compiler': {'path':sdk.ES2ABC,'sha256':sdk.sha(sdk.ES2ABC)},
          'disassembler':{'path':sdk.DISASM,'sha256':sdk.sha(sdk.DISASM)},
          'fixtures':[], 'node_differentials':0}
sources = [fixtures] if fixtures.is_file() else sorted(fixtures.glob('*.js'))
for source in sources:
    name=source.stem
    out=root/name
    out.mkdir()
    original=out/'original.mjs'
    original.write_text(source.read_text())
    row={'fixture':name,'compilations':[]}
    levels = [('default', None), ('O0', 0), ('O1', 1)]
    if name in approximate | private_handlers | class_keys | static_private_members | {'class_key_effect', 'private_static_handler'}:
        levels.append(('O2', 2))
    for mode, level in levels:
        abc=out/(mode+'.abc')
        command=[sdk.ES2ABC,'--module','--merge-abc',f'--record-name={name}',
                 '--source-file=input.js','--extension=js',f'--output={abc}']
        if level is not None:
            command.append(f'--opt-level={level}')
        command.append(str(source))
        assert sdk.run(command, out/(mode+'.compile.log'))==0
        exported=out/(mode+'-export')
        subprocess.run([engine,str(abc),str(exported),'--debug-artifacts','--value-source','--language-source','--workers','8'],
                       check=True,capture_output=True)
        records=[r for r in json.loads((exported/'manifest.json').read_text())['records']
                 if r.get('source_status') in (0,3,5)]
        assert len(records)==1,(name,records)
        record=records[0]
        result={'mode':mode,'command':command,'abc_sha256':sdk.sha(abc),'published':record['source_status']==0}
        expected = refusals.get(name)
        if expected is not None:
            assert record['source_status']==3,(name,record)
            if name == 'computed_shadow':
                assert record.get('source_failure_domain') == 'record_program',record
                assert record.get('source_error') == 6,record
            causes=record.get('source_failure',{}).get('causes',record.get('source_causes',[]))
            assert [(c['domain'],c['value']) for c in causes]==expected,(name,record)
            result['refusal']=causes
            row['compilations'].append(result)
            continue
        if name in approximate:
            assert record['source_status']==5,(name,record)
            emitted=exported/record['approximate_source']
            assert 'APPROXIMATE' in emitted.read_text()
            result['approximate']=True
        else:
            assert result['published'],(name,record)
            emitted=exported/record['source']
        if emitted.suffix == '.ets' and name in private_handlers | static_private_members:
            module = out/(mode+'-node.mjs')
            module.write_bytes(emitted.read_bytes())
            emitted = module
        subprocess.run(['node','--check',str(emitted)],check=True,capture_output=True)
        scenarios = ('plain','setter','seed-throw','event-throw','map-throw','seed-get-throw','event-get-throw','replace-map')
        if name in approximate:
            scenarios += ('symbol','proto','index','key-throw','second-throw')
        if name == 'relocated_static':
            scenarios += ('iterator-next-throw','iterator-short','iterator-close-throw')
        if name in class_keys:
            scenarios = ('plain','primitive','symbol','proto','index','key-throw')
        for scenario in scenarios:
            values=[subprocess.run(['node','--input-type=module','-e',class_key_runner if name in class_keys else runner,str(s),scenario],
                                  check=True,capture_output=True,text=True).stdout
                    for s in (original,emitted)]
            assert values[0]==values[1],(name,mode,scenario,values)
            report['node_differentials']+=1
        if result["published"]:
            record_node(abc, exported, original, Path(__file__), len(scenarios), engine)
        adapted=out/(mode+'-emitted.js')
        adapted.write_text(re.sub(r' as "([A-Za-z_$][\w$]*)"',r' as \1',emitted.read_text()))
        newabc=out/(mode+'-emitted.abc')
        recompile=[*command[:-1]]
        recompile=[f'--output={newabc}' if x.startswith('--output=') else x for x in recompile]
        recompile.append(str(adapted))
        assert sdk.run(recompile,out/(mode+'-emitted.compile.log'))==0
        texts=[]
        for side,path in [('original',abc),('emitted',newabc)]:
            pa=out/(mode+'-'+side+'.pa')
            assert sdk.run([sdk.DISASM,str(path),str(pa)],out/(mode+'-'+side+'.disasm.log'))==0
            texts.append(sdk.assembly(pa))
        methods=[dict(re.findall(r'^(\.function [^\n]+)\n(.*?^})',t,re.M|re.S)) for t in texts]
        result.update(recompile=recompile,identical=texts[0]==texts[1],methods=[
            {'method':m,'identical':methods[0].get(m)==methods[1].get(m)}
            for m in sorted(methods[0].keys()|methods[1].keys())])
        (out/(mode+'.diff')).write_text(''.join(difflib.unified_diff(texts[0].splitlines(True),texts[1].splitlines(True),fromfile='original',tofile='emitted')))
        row['compilations'].append(result)
    report['fixtures'].append(row)
(root/'summary.json').write_text(json.dumps(report,indent=2)+'\n')
print(json.dumps({'fixtures':len(sources),'published':sum(s.stem in published for s in sources),
                  'approximate':sum(s.stem in approximate for s in sources),
                  'refused':sum(s.stem in refusals for s in sources),'node_differentials':report['node_differentials'],
                  'sdk_exact_records':sum(c.get('identical',False) for r in report['fixtures'] for c in r['compilations']),
                  'report':str(root/'summary.json')}))
