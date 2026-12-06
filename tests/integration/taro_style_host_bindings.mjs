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

function observe(text, failure) {
  const marker = {};
  const setter = isolateSetter(text, failure, marker);
  const failSet = failure === 'write';
  let trace = '';
  let index = 0;
  const iterator = {
    get next() {
      trace += 'get next;';
      return function() {
        assert.equal(this, iterator);
        const at = index++;
        trace += `next:${at};`;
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
  if (failSet) Object.defineProperty(Array.prototype, '0', {
    configurable: true,
    set(value) { trace += `set:${value};`; throw marker; },
  });
  let completion = 'return';
  try {
    call(setter, receiver, [value]);
  } catch (error) {
    completion = error;
  } finally {
    if (failSet) delete Array.prototype[0];
  }
  assert.equal(completion, failure ? marker : 'return');
  return trace;
}

try {
  writeFileSync(selection, [...ids.keys()].join('\n') + '\n');
  const plain = runExport('ordinary', ['--debug-artifacts']);
  const debug = runExport('hosted-debug', ['--debug-artifacts', ...host]);
  const sources = runExport('hosted-source', host);
  assert.equal(readdirSync(sources, {recursive: true, withFileTypes: true}).filter(file => file.isFile()).length, 2);
  for (const row of inspect(plain)) {
    assert.equal(row.source_complete, false);
    assert.equal(row.host_operations, undefined);
    assert.deepEqual(row.source_omitted_members.map(gap => [gap.method, gap.pc]), [ids.get(row.entity)]);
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
    assert.equal(observe(text, 'acquire'), '');
    assert.equal(observe(text, 'call'), 'iterator;get next;');
    assert.equal(observe(text, 'check'), 'iterator;get next;next:0;');
    // The pinned bytecode propagates the setter's exception from its step
    // handler without obtaining the iterator's return property.
    assert.equal(observe(text, 'write'), 'iterator;get next;next:0;next:1;set:red;');
  }
  console.log('Both hosted style setters retain their bindings and iterator write-failure behavior');
} finally {
  rmSync(work, {recursive: true, force: true});
}
