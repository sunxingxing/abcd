import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readdirSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join, relative} from 'node:path';

const [engine, sample] = process.argv.slice(2);
const ids = new Map([[6900048, [6910622, 373]], [6917464, [6917786, 358]]]);
const bindings = {
  acquire_iterator: 'styleAcquire',
  check_object: 'styleCheckObject',
  call_receiver: 'styleCall',
};
const host = ['--host-iterator-bindings', ...Object.values(bindings)];
const work = mkdtempSync(join(process.cwd(), 'abcd-taro-style-'));
const selection = join(work, 'entities.txt');
const call = Reflect.apply;
const iteratorKey = Symbol.iterator;

function runExport(name, options) {
  const output = join(work, name);
  execFileSync(engine, [sample, output, '--workers', '8', '--entities', selection, ...options], {
    env: {...process.env, ABCD_DEBUG_ARTIFACTS: '0'},
  });
  return output;
}

function inspect(output) {
  const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
  assert.equal(manifest.sha256, 'f7e531cc2f77511c7d349873b8bf38a47726c4964585f6fe8ebcd878cad50025');
  assert.deepEqual(manifest.records.map(row => row.entity), [...ids.keys()]);
  return manifest.records;
}

function isolateSetter(text, failure, marker) {
  const setters = [...text.matchAll(/^  set cssText\([^\n]*\) \{\n[\s\S]*?^  \}/gm)];
  assert.equal(setters.length, 1);
  // These are test bindings. Execute the emitted setter without its application
  // imports while retaining the caller's iterator, receiver and thrown object.
  // Inject failures independently so the output must propagate the exact
  // exception supplied by each host operation at its original stage.
  const acquire = value => {
    if (failure === 'acquire') throw marker;
    const method = value[iteratorKey];
    return typeof method === 'function' ? call(method, value, []) : method;
  };
  const check = value => {
    if (failure === 'check') throw marker;
    if (value === null || (typeof value !== 'object' && typeof value !== 'function')) throw new TypeError();
  };
  const callReceiver = (callee, receiver, args) => {
    if (failure === 'call') throw marker;
    return call(callee, receiver, args);
  };
  const wrapper = Function(...Object.values(bindings), 'isUndefined', 'isNull', '$local101', '$local102',
    `"use strict"; return class { ${setters[0][0]} };`);
  // Isolate style bookkeeping from the iteration being compared.
  const fixture = wrapper(acquire, check, callReceiver, value => value === undefined, value => value === null,
    () => {}, () => {});
  return Object.getOwnPropertyDescriptor(fixture.prototype, 'cssText').set;
}

function observe(text, failure, replaceNext = false) {
  const marker = {};
  const setter = isolateSetter(text, failure, marker);
  const readOnly = failure === 'readonly';
  const ignoreWrite = failure === 'ignore-write';
  const inheritedIndex = readOnly || ignoreWrite || failure === 'write';
  let trace = '';
  let index = 0;
  const iterator = {
    get next() {
      trace += 'get next;';
      return function() {
        assert.equal(this, iterator);
        const at = index++;
        trace += `next:${at};`;
        if (replaceNext && at === 0) Object.defineProperty(iterator, 'next', {value() {
          assert.fail('iterator advancement re-read the cached next method');
        }});
        return at < 3 ? {value: ['color', 'red', 'blue'][at], done: false} : {done: true};
      };
    },
    get return() {
      trace += 'get return;';
      return () => ({});
    },
  };
  const value = {split() {
    return [{trim() { return this; }, split() {
      return {[iteratorKey]() { trace += 'iterator;'; return iterator; }};
    }}];
  }};
  const receiver = {_st: {}, el: {_attrs: {}}, _usedStyleProp: [], setProperty(name, value) {
    trace += `style:${name}=${value};`;
  }};
  if (inheritedIndex) Object.defineProperty(Array.prototype, '0', {
    configurable: true,
    set: readOnly ? undefined : value => {
      trace += `set:${value};`;
      if (failure === 'write') throw marker;
    },
  });
  let completion = 'return';
  try {
    call(setter, receiver, [value]);
  } catch (error) {
    completion = error;
  } finally {
    if (inheritedIndex) delete Array.prototype[0];
  }
  if (readOnly) assert.ok(completion instanceof TypeError);
  else assert.equal(completion, failure && !ignoreWrite ? marker : 'return');
  return trace;
}

function observeListener(text, failure) {
  // The runtime also uses the receiver binding outside of iteration. The saved
  // callable must survive the effects of copying the third argument.
  const methods = [...text.matchAll(/^  addEventListener\([^\n]*\) \{\n[\s\S]*?^  \}/gm)];
  const listeners = methods.filter(([method]) => method.includes('hooks.call("onAddEvent", '));
  assert.equal(listeners.length, 1);
  const trace = [];
  const marker = {};
  const callReceiver = (callee, receiver, args) => {
    trace.push('call');
    assert.equal(callee, saved);
    assert.equal(receiver, target);
    assert.equal(args.length, 3);
    assert.equal(args[0], 'click');
    assert.equal(typeof args[1], 'function');
    assert.deepEqual(args[2], {once: false, extra: 42});
    if (failure === 'host') throw marker;
    return call(callee, receiver, args);
  };
  const build = Function(bindings.call_receiver, 'hooks', 'isObject',
    `"use strict"; return class { ${listeners[0][0]} };`);
  const fixture = build(callReceiver, {call(event) { trace.push(event); }}, value => typeof value === 'object');
  const listener = function() { assert.equal(this, target); trace.push('listener'); };
  let registered;
  const target = {get addEventListener() { trace.push('lookup'); return saved; },
    removeEventListener(name, handler) {
      assert.equal(name, 'click');
      assert.equal(handler, registered);
      trace.push('remove');
    }};
  const saved = function(name, handler, options) {
    trace.push('saved');
    assert.equal(this, target);
    assert.equal(name, 'click');
    assert.deepEqual(options, {once: false, extra: 42});
    if (failure === 'saved') throw marker;
    registered = handler;
    call(handler, this, []);
  };
  const options = {once: true, get extra() {
    trace.push('copy');
    Object.defineProperty(target, 'addEventListener', {get() { assert.fail('callee was re-read'); }});
    if (failure === 'copy') throw marker;
    return 42;
  }};
  const run = () => call(fixture.prototype.addEventListener, target, ['CLICK', listener, options]);
  if (failure) assert.throws(run, error => error === marker);
  else assert.equal(run(), undefined);
  return trace;
}

try {
  writeFileSync(selection, [...ids.keys()].join('\n') + '\n');
  const plain = runExport('ordinary', ['--debug-artifacts']);
  const debug = runExport('hosted-debug', ['--debug-artifacts', ...host]);
  const sources = runExport('hosted-source', host);
  assert.equal(readdirSync(sources, {recursive: true, withFileTypes: true}).filter(file => file.isFile()).length, 2);
  const ordinary = new Map();
  for (const row of inspect(plain)) {
    assert.equal(row.source_complete, false);
    assert.equal(row.host_operations, undefined);
    assert.deepEqual(row.source_omitted_members.map(gap => [gap.method, gap.pc]), [ids.get(row.entity)]);
    ordinary.set(row.entity, row.incomplete_source);
  }
  for (const row of inspect(debug)) {
    assert.equal(row.source_complete, true, JSON.stringify(row.source_failure ?? row.source_omitted_members));
    assert.deepEqual(row.host_operations, bindings);
    const path = join(sources, relative('sources', row.source));
    const bytes = readFileSync(path);
    assert.deepEqual(bytes, readFileSync(join(debug, row.source)));
    execFileSync(process.execPath, ['--check', path]);
    const [method, pc] = ids.get(row.entity);
    const {positions} = JSON.parse(readFileSync(join(debug, row.method_positions), 'utf8'));
    const writes = positions.filter(at => at.method === method && at.pc === pc && at.origin_kind === 'instruction');
    assert.equal(writes.length, 1);
    const write = bytes.subarray(writes[0].begin[0], writes[0].end[0]).toString('utf8');
    assert.match(write, /\[.*\] = /);
    const text = bytes.toString('utf8');
    assert.equal(observe(text), 'iterator;get next;next:0;next:1;next:2;next:3;style:color=red:blue;');
    assert.equal(observe(text, undefined, true), 'iterator;get next;next:0;next:1;next:2;next:3;style:color=red:blue;');
    assert.equal(observe(text, 'acquire'), '');
    assert.equal(observe(text, 'call'), 'iterator;get next;');
    assert.equal(observe(text, 'check'), 'iterator;get next;next:0;');
    // The pinned bytecode propagates the setter's exception from its step
    // handler without obtaining the iterator's return property.
    assert.equal(observe(text, 'write'), 'iterator;get next;next:0;next:1;set:red;');
    assert.equal(observe(text, 'readonly'), 'iterator;get next;next:0;next:1;');
    // A successful setter can leave the index absent. A direct own-property
    // write would fill the hole and change the resulting style value.
    assert.equal(observe(text, 'ignore-write'),
      'iterator;get next;next:0;next:1;set:red;next:2;next:3;style:color=:blue;');
    if (row.entity === 6900048) {
      const nativeText = readFileSync(join(plain, ordinary.get(row.entity)), 'utf8');
      assert.deepEqual(observeListener(text), ['onAddEvent', 'lookup', 'copy', 'call', 'saved', 'listener', 'remove']);
      assert.deepEqual(observeListener(text, 'host'), ['onAddEvent', 'lookup', 'copy', 'call']);
      for (const failure of [undefined, 'copy', 'saved']) {
        assert.deepEqual(observeListener(text, failure).filter(event => event !== 'call'),
          observeListener(nativeText, failure));
      }
    }
  }
  console.log('Both hosted style setters and the saved listener call retain their receivers and exception order');
} finally {
  rmSync(work, {recursive: true, force: true});
}
