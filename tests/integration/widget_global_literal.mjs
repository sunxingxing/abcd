// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {spawnSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';
import {tmpdir} from 'node:os';
import {stripTypeScriptTypes} from 'node:module';
import vm from 'node:vm';
import {verifyWidgetConstructors} from './widget_constructor_state.mjs';
import {verifyWidgetRecord} from './widget_record_state.mjs';
import {createHash} from 'node:crypto';
import {classMethodProfiles} from './record_style.mjs';
import {verifySignatures} from './signature_shapes.mjs';

// Paired oracle is test-only. Run registered callbacks in a controlled host;
// Actual constructor state is checked separately; platform lifecycle is bounded.
const [tool, root] = process.argv.slice(2);
const temporary = mkdtempSync(join(tmpdir(), 'abcd-widget-global-'));
async function trace(source, image, fail, replace) {
  const events = [], callbacks = [], handlers = [], components = new Map(), failure = {}, constructorStop = {};
  const event = (label, args = []) => { events.push([label, JSON.parse(JSON.stringify(args))]);
    if (label === fail) throw failure; };
  let captured, instance;
  const globals = {ViewPU: class { constructor() { captured = new.target; throw constructorStop; } },
    LocalStorage: class {}, ViewStackProcessor: {AllocateNewElmetIdForNextComponent() { return 1; },
      StartGetAccessRecordingFor() {}, StopGetAccessRecording() {}}, loadEtsCard() { assert.fail('constructor must stop first'); }};
  globals.postCardAction = function (target, options) {
    assert.equal(this, undefined); assert.equal(target, instance); event('postCardAction', [options]);
  };
  for (const label of ['Flex', 'Row', 'Text', 'Span', 'If', 'Image']) {
    let component;
    component = new Proxy({}, {get(_object, key) { event(`get:${label}.${String(key)}`);
      return function (...args) { assert.equal(this, component);
        if (label === 'Flex' && key === 'create') {
          assert.deepEqual(Object.keys(args[0]), ['direction']);
          const descriptor = Object.getOwnPropertyDescriptor(args[0], 'direction');
          assert.ok(descriptor.writable && descriptor.enumerable && descriptor.configurable);
          assert.equal(descriptor.value, replace ? 'replacement' : 'column');
        }
        event(`call:${label}.${String(key)}`, args.map(value => typeof value === 'function' ? '<callback>' : value));
        if (typeof args[0] === 'function') handlers.push(args[0]);
      };
    }});
    globals[label] = component; components.set(component, label);
  }
  const context = vm.createContext(globals);
  const module = new vm.SourceTextModule(source, {context});
  await module.link(() => assert.fail('WidgetCard has no imports'));
  await assert.rejects(module.evaluate(), error => error === constructorStop);
  assert.ok(captured);
  instance = Object.create(captured.prototype);
  instance.observeComponentCreation2 = function (callback, component) {
    assert.equal(this, instance); callbacks.push({callback, component});
  };
  instance.ifElseBranchUpdateFunction = function (branch, callback) {
    assert.equal(this, instance); event('branch', [branch]); callback();
  };
  for (const [key, value] of [['formId', 'form'], ['text', 'text'], ['image', image]])
    Object.defineProperty(instance, key, {get() { event(`instance:${key}`); return value; }});
  const directions = {get Column() {
    assert.equal(this, directions); event('direction:Column');
    if (replace) {
      const replacement = new Proxy({}, {get(_object, key) { event(`get:replacementFlex.${String(key)}`);
        return function (...args) { assert.equal(this, replacement);
          event(`call:replacementFlex.${String(key)}`, args.map(value => typeof value === 'function' ? '<callback>' : value));
          if (typeof args[0] === 'function') handlers.push(args[0]);
        };
      }});
      Object.defineProperty(context, 'Flex', {value: replacement, configurable: true});
    }
    return replace ? 'replacement' : 'column';
  }};
  Object.defineProperty(context, 'FlexDirection', {get() { event('global:FlexDirection'); return directions; }});
  events.length = 0;
  try {
    instance.initialRender();
    for (let i = 0; i < callbacks.length; ++i) callbacks[i].callback(17, true);
    for (const handler of handlers) handler();
    return {events, registered: callbacks.map(({component}) => components.get(component))};
  } catch (error) {
    // Node's contextified external global getter may replace its thrown value
    // with ReferenceError during name lookup; compare the observed host trace.
    if (error !== failure && error.name !== 'TypeError' && error.name !== 'ReferenceError') throw error;
    return {events, registered: callbacks.map(({component}) => components.get(component)),
      threw: error === failure ? 'injected' : error.name};
  }
}
try {
  let scenarios = 0, constructors = 0, throws = 0, mutations = 0;
  const sources = [];
  const index = JSON.parse(readFileSync(new URL('../corpus/paired-index.json', import.meta.url), 'utf8')).entries;
  for (const [file, entity] of [['modules.abc', 12347], ['widgets.abc', 564]]) {
    const output = join(temporary, file);
    const selection = join(temporary, file + '.entities.txt');
    writeFileSync(selection, `${entity}\n`);
    const run = spawnSync(tool, [join(root, file), output, '--value-source',
      '--workers', '8', '--entities', selection], {encoding: 'utf8'});
    assert.equal(run.status, 0, run.stderr);
    const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
    const bytes = readFileSync(join(root, file));
    const identity = index.find(item => item.corpus_id === 'paired' &&
      item.relative_path === `push-kit-sample-code-clientdemo-arkts/${file}`);
    assert.equal(createHash('sha256').update(bytes).digest('hex'), identity.sha256);
    assert.equal(bytes.length, identity.size); assert.equal(manifest.sha256, identity.sha256);
    assert.equal(manifest.source_route, 'value_tree'); assert.equal(manifest.source_contract, 'language_source_v10');
    assert.deepEqual(manifest.records.map(row => row.entity), [entity]);
    const record = manifest.records.find(item => item.entity === entity);
    assert.equal(record.source_complete, true); assert.equal(record.legacy_writer_used, undefined);
    const generated = readFileSync(join(output, record.source), 'utf8');
    // Receiver identity belongs to the initialized invocation, even across
    // copies/branches and arbitrary parent object returns. Avoid a duplicate
    // register-like snapshot around the native super result.
    assert.doesNotMatch(generated, /\b(?:arg|local|binding|value|result|update|error|exception|sentinel|key)\d+\b\s*=\s*super\(/);
    assert.match(generated, /(?:this|super\([^()]*\))\.__formId = this\.createLocalStorageProp\(/);
    sources.push({file, generated});
  }
  // Finish every ABC-only export before opening the independent source oracle.
  for (const {file, generated} of sources) {
    const paired = stripTypeScriptTypes(readFileSync(join(root, file === 'widgets.abc' ? 'src_widget' : 'src',
      'entry/src/main/ets/widget/pages/WidgetCard.ts'), 'utf8'));
    verifySignatures(generated, paired, file + ' native signatures');
    assert.deepEqual(classMethodProfiles(generated), classMethodProfiles(paired), file + ' native method bodies');
    const checked = await verifyWidgetConstructors(generated, paired);
    constructors += checked.pairedCases; throws += checked.throwCases; mutations += checked.mutations;
    console.log(JSON.stringify({file, ...(await verifyWidgetRecord(generated, paired))}));
    for (const image of ['', 'payload', undefined, Symbol('image')]) for (const replace of [false, true])
      for (const fail of ['', 'global:FlexDirection', 'direction:Column', 'get:Flex.create', 'call:Flex.create',
        'get:Flex.padding', 'call:Flex.padding', 'get:Flex.onClick', 'call:Flex.onClick', 'instance:image', 'postCardAction']) {
        assert.deepEqual(await trace(generated, image, fail, replace), await trace(paired, image, fail, replace),
          `${file}/${String(image)}/${replace}/${fail}`);
        ++scenarios;
      }
  }
  console.log(`Paired WidgetCard globals: ${scenarios} bounded callback/effect scenarios passed`);
  console.log(`Actual WidgetCard constructors: ${constructors} paired, ${throws} injected throws, ${mutations} mutations rejected`);
} finally { rmSync(temporary, {recursive: true, force: true}); }
