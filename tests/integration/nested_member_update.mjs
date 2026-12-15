// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [structure, compiler] = process.argv.slice(2);
const root = mkdtempSync(join(process.cwd(), 'abcd-nested-member-update-'));
const cases = {
  selectedSavedBeforeGet: 'export function run(receiver, choose, arm) { const old = receiver.value++; return receiver.action(old, choose() ? arm(1) : arm(0)); }',
  selectedAfterUpdate: 'export function run(receiver, choose, arm) { return receiver.action(receiver.value++, choose() ? arm(1) : arm(0)); }',
  selectedBetweenUpdates: 'export function run(receiver, choose, arm, other) { return receiver.action(receiver.value++, choose() ? arm(1) : arm(0), --other.value); }',
  selectedBeforeUpdate: 'export function run(receiver, choose, arm) { return receiver.action(choose() ? arm(1) : arm(0), ++receiver.value); }',
  selectedUpdateArm: 'export function run(receiver, choose, arm) { return receiver.action(choose() ? ++receiver.value : arm(0)); }',
  selectedUpdateField: 'export function run(receiver, choose, arm, other) { return receiver.action({frame: choose() ? ++other.value : receiver.value--, done: arm(1)}); }',
  selectedComputedUpdateField: "export function run(receiver, choose, arm, other) { return receiver.action({first: arm(0), frame: choose() ? (other[arm('value')] += arm(2)) : arm(3), last: arm(4)}); }",
  selectedNestedUpdate: 'export function run(receiver, choose, arm, other) { return receiver.action(arm(0), choose() ? (arm(1) ? ++other.value : arm(2)) : receiver.value++); }',
  selectedStagedUpdate: `export function run(receiver, choose, arm, other) {
    if (choose() && !arm(0)) return;
    other.status = receiver.status;
    receiver.action({label: "frame", data: {before: arm(1), current: ++receiver.value, after: arm(2)}});
  }`,
  selectedStagedWrappedUpdate: `export function run(receiver, choose, arm, other) {
    if (choose() && !arm(0)) return;
    other.status = receiver.status;
    receiver.action({label: "frame", data: {before: arm(1), current: arm(++receiver.value), after: arm(2)}});
  }`,
  selectedPrebuiltUpdate: `export function run(receiver, choose, arm, other) {
    if (choose() && !arm(0)) return;
    const payload = {label: "frame", data: {before: arm(1), current: (other.status = arm(2)), after: arm(3)}};
    return receiver.action(payload, ++receiver.value);
  }`,
  selectedUpdateCatch: 'export function run(receiver, choose, arm, other) { let state; try { return receiver.action(choose() ? (state = 1, ++other.value) : arm(0)); } catch (error) { return arm(state, error); } }',
  capturedBase: `export function run(receiver, branch, report) {
    return async () => {
      try {
        await receiver.before();
        if (branch) receiver.action("value", ++receiver.counter.value);
        receiver.end();
      } catch (error) { report(error); }
    };
  }`,
  captured: 'export function run(receiver) { return async function run(factor) { await receiver.action(++receiver.value * factor); }; }',
  postfix: 'export async function run(receiver, counter, factor) { await receiver.action(counter.value++ * factor); }',
  live: 'export let shared; export function set(v) { shared = v; } export async function run(factor) { await shared.action(++shared.value * factor); }',
  direct: 'export async function run(receiver, counter) { await receiver.action(++counter.value); }',
  catchResult: 'export async function run(receiver, counter, factor, report) { let value = 0; try { return await receiver.action((value = ++counter.value) * factor); } catch (error) { return report(value, error); } }',
};
const inputs = [0, -0, NaN, '4', 3n];
const faults = ['normal', 'callee', 'get', 'convert', 'set', 'invoke', 'reassign'];
let comparisons = 0;

async function observe(module, name, value, fault, branch) {
  const selected = name.startsWith('selected');
  const events = [];
  const error = {fault};
  const event = (kind, ...args) => {
    events.push([kind, ...args]);
    if (fault === kind) throw error;
  };
  const counter = (label, obj) => Object.defineProperty(obj, 'value', {
    get() {
      event('get', label, this === obj);
      return {[Symbol.toPrimitive](hint) { event('convert', hint); return value; }};
    },
    set(v) {
      event('set', label, this === obj, v);
      if (selected) Object.defineProperty(obj, 'action', {value: () => event('replacement')});
    },
  });
  const receiver = counter('original', {});
  const alternate = counter('alternate', {});
  const sink = function (...args) { event('invoke', this === receiver, args); };
  const nested = counter('nested', {});
  Object.defineProperties(receiver, {
    counter: {get() {
      event('base', this === receiver);
      if (fault === 'reassign') Object.defineProperty(receiver, 'action', {
        value: () => event('replacement'), configurable: true,
      });
      return nested;
    }},
    before: {value() { event('before', this === receiver); }},
    end: {value() { event('end', this === receiver); }},
  });
  Object.defineProperty(receiver, 'action', { configurable: true, get() {
    event('callee', this === receiver);
    if (fault === 'reassign' && name === 'live') module.set(alternate);
    return sink;
  }});
  const factor = typeof value === 'bigint' ? 2n : 2;
  const caught = (saved, failure) => { events.push(['catch', saved, failure === error]); return 'caught'; };
  let pending;
  try {
    if (selected) {
      const choose = () => { event('choose'); return branch; };
      const arm = ordinal => { event('arm', ordinal); return ordinal; };
      return {events, outcome: module.run(receiver, choose, arm, alternate)};
    }
    if (name === 'capturedBase') {
      pending = module.run(receiver, branch, failure => events.push(['catch', failure === error]))();
    } else if (name === 'captured') pending = module.run(receiver)(factor);
    else if (name === 'live') { module.set(receiver); pending = module.run(factor); }
    else pending = module.run(receiver, receiver, factor, caught);
  } catch (failure) { return {events, synchronous: failure === error, kind: failure.constructor.name}; }
  assert(pending instanceof Promise);
  try { return {events, outcome: await pending}; }
  catch (failure) { return {events, rejected: failure === error, kind: failure.constructor.name}; }
}

function observeUpdateReceiver(run, value, fault) {
  const events = [];
  const marker = {};
  const event = (name, result) => {
    events.push(name);
    if (events.length === fault) throw marker;
    return result;
  };
  const tag = {};
  const owner = {get action() {
    return event('outer lookup', function(first, result, observed) {
      assert.equal(this, owner);
      assert.equal(first, tag);
      return event('invoke original', [result, observed]);
    });
  }};
  const counter = {
    get count() {
      return event('get count', {[Symbol.toPrimitive](hint) {
        return event('coerce ' + hint, value);
      }});
    },
    set count(next) {
      event('set count ' + String(next) + ' ' + typeof next);
      Object.defineProperty(owner, 'action', {get() {
        return event('replacement lookup', function(first, result, observed) {
          assert.equal(this, owner);
          assert.equal(first, tag);
          return event('invoke replacement', [result, observed]);
        });
      }});
    },
    caught(error) {
      assert.equal(this, counter);
      events.push(error === marker ? 'caught original' : error.name);
      return 'caught';
    },
  };
  const formats = [Number.prototype, BigInt.prototype, String.prototype];
  const descriptors = formats.map(proto => Object.getOwnPropertyDescriptor(proto, 'toString'));
  for (const [i, proto] of formats.entries()) {
    Object.defineProperty(proto, 'toString', {configurable: true, get() {
      const base = this;
      return event('inner lookup', function() {
        assert.equal(this, base);
        const tag = Object.is(this, -0) ? '-0' : String(this);
        return event('inner call', tag + ' ' + typeof this);
      });
    }});
  }
  try {
    const delta = typeof value === 'bigint' ? 1n : 1;
    return {result: run(owner, counter, tag, 'count', delta), events};
  } finally {
    for (const [i, proto] of formats.entries()) Object.defineProperty(proto, 'toString', descriptors[i]);
  }
}

async function checkUpdateReceivers() {
  const fixtures = {
    postfix: 'return owner.action(tag, (counter.count++).toString());',
    prefix: 'return owner.action(tag, (--counter.count).toString());',
    keyed: 'return owner.action(tag, (counter[key]++).toString());',
    keyedDecrement: 'return owner.action(tag, (counter[key]--).toString());',
    compound: 'return owner.action(tag, (counter.count += delta).toString());',
    retained: 'const saved = counter.count++; return owner.action(tag, saved.toString(), saved);',
  };
  const load = text => import('data:text/javascript,' + encodeURIComponent(text));
  let scenarios = 0;
  for (const [name, body] of Object.entries(fixtures)) {
    const text = `export function run(owner, counter, tag, key, delta) {
      try { ${body} } catch (error) { return counter.caught(error); }
    }`;
    const original = (await load(text)).run;
    const input = join(root, `update-receiver-${name}.js`);
    writeFileSync(input, text);
    for (const level of [0, 2]) {
      const label = `update-receiver-${name}-O${level}`;
      const out = join(root, label), abc = out + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=24',
        `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(structure, [abc, out, '--debug-artifacts', '--workers', '8']);
      const {records} = JSON.parse(readFileSync(join(out, 'manifest.json'), 'utf8'));
      const record = records.find(r => r.source_status !== 2);
      assert.ok(record?.source_complete, `${label} ${JSON.stringify(record?.source_failure)}`);
      const recovered = (await load(readFileSync(join(out, record.source), 'utf8'))).run;
      for (const value of [-0, NaN, '4', 3n]) {
        const expected = observeUpdateReceiver(original, value, 0);
        assert(expected.events.includes(name === 'retained' ? 'invoke replacement' : 'invoke original'));
        assert.equal(expected.events.filter(item => item === 'inner lookup').length, 1);
        assert.equal(expected.events.filter(item => item.startsWith('coerce')).length, 1);
        for (let fault = 0; fault <= expected.events.length; ++fault) {
          assert.deepEqual(observeUpdateReceiver(recovered, value, fault),
            observeUpdateReceiver(original, value, fault), `${label}/${String(value)}/${fault}`);
          ++scenarios;
        }
      }
    }
  }
  console.log(`${scenarios} member update receiver comparisons`);
}

async function checkSelectedUpdateOperands() {
  const right = 'table[model?.key].value - receiver.offset';
  const programs = {
    named: `return receiver.emit((receiver.data.head -= ${right}), receiver.data.left,
      receiver.offset - 2 * options.factor - receiver.data.right);`,
    wrapped: `return receiver.data.output = receiver.emit((receiver.data.head -= ${right}),
      receiver.data.left, receiver.offset - 2 * options.factor - receiver.data.right);`,
    computed: `return receiver.data.output = receiver.emit((receiver.data[options.name] -= ${right}),
      receiver.data.left, receiver.offset - 2 * options.factor - receiver.data.right);`,
    separate: `const value = receiver.data.head -= ${right};
      return receiver.emit(value, receiver.data.left, receiver.offset);`,
    distinctBases: `return receiver.emit((receiver.other.head = receiver.data.head - (${right})),
      receiver.data.left, receiver.offset - 2 * options.factor - receiver.data.right);`,
  };
  const load = text => import('data:text/javascript,' + encodeURIComponent(text));
  const observe = (run, modelKind, fault) => {
    const events = [];
    const marker = {};
    const at = (name, value) => {
      events.push(name);
      if (events.length === fault) throw marker;
      return value;
    };
    const object = label => ({
      get head() { return at(label + ' get', {[Symbol.toPrimitive]() { return at(label + ' coerce', 11); }}); },
      set head(value) {
        assert.equal(this, label === 'primary' ? data : other);
        at(label + ' set ' + value);
        Object.defineProperty(receiver, 'emit', {value(...args) {
          assert.equal(this, receiver);
          return at('replacement call', args.join(','));
        }});
      },
      get left() { return at(label + ' left', 2); },
      get right() { return at(label + ' right', 3); },
      set output(value) { assert.equal(this, data); at(label + ' output ' + value); },
    });
    const data = object('primary'), other = object('other');
    const receiver = {
      get data() { return at('base', data); },
      get other() { return at('other base', other); },
      get offset() { return at('offset', 7); },
      get emit() {
        Object.defineProperty(receiver, 'emit', {value() { assert.fail('Looked up the callee twice'); }});
        return at('callee', function(...args) {
          assert.equal(this, receiver);
          return at('call', args.join(','));
        });
      },
    };
    const model = modelKind === 'present' ? { get key() { return at('key', 'chosen'); } } :
      modelKind === 'null' ? null : undefined;
    const entry = {get value() { return at('selected', {[Symbol.toPrimitive]() { return at('rhs coerce', 4); }}); }};
    const table = {get chosen() { return at('chosen entry', entry); },
      get undefined() { return at('other entry', entry); }};
    const options = {
      get name() { return at('set key', {[Symbol.toPrimitive]() { return at('set key coerce', 'head'); }}); },
      get factor() { return at('factor', 2); },
    };
    try { return {events, result: run(receiver, model, table, options)}; }
    catch (error) { assert.equal(error, marker); return {events, fault: true}; }
  };
  let scenarios = 0;
  for (const [name, body] of Object.entries(programs)) {
    const source = `export function run(receiver, model, table, options) { ${body} }`;
    const original = (await load(source)).run;
    const input = join(root, `selected-update-operands-${name}.js`);
    writeFileSync(input, source);
    for (const level of [0, 2]) {
      const output = join(root, `selected-update-operands-${name}-O${level}`);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=24',
        `--opt-level=${level}`, `--output=${output}.abc`, input]);
      execFileSync(structure, [output + '.abc', output, '--debug-artifacts', '--workers', '8']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      assert.ok(record?.source_complete, `${name}/O${level} ${JSON.stringify(record?.source_failure)}`);
      const recovered = (await load(readFileSync(join(output, record.source), 'utf8'))).run;
      for (const model of ['present', 'null', 'undefined']) {
        const expected = observe(original, model, 0);
        assert(expected.events.includes(name === 'separate' ? 'replacement call' : 'call'));
        for (let fault = 0; fault <= expected.events.length; ++fault) {
          assert.deepEqual(observe(recovered, model, fault), observe(original, model, fault), `${name}/O${level}/${model}/${fault}`);
          ++scenarios;
        }
      }
    }
  }
  console.log(`${scenarios} selected member update operand comparisons`);
}

try {
  for (const [name, code] of Object.entries(cases)) {
    const path = join(root, name + '.js');
    writeFileSync(path, code);
    const original = await import('data:text/javascript,' + encodeURIComponent(code));
    for (const level of [0, 2]) {
      const label = `${name}-O${level}`;
      const abc = join(root, label + '.abc');
      const output = join(root, label);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=24',
        `--opt-level=${level}`, `--output=${abc}`, path]);
      execFileSync(structure, [abc, output, '--debug-artifacts', '--workers', '8', '--value-source']);
      const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const records = manifest.records.filter(record => record.source_status !== 2);
      assert.equal(records.length, 1, label);
      const [record] = records;
      if (name === 'selectedSavedBeforeGet' && !record.source_complete) {
        // If the earlier update cannot be materialized, moving it after
        // GetValue would invoke the old action instead of its replacement.
        assert(record.source_failure?.evaluation, label);
        continue;
      }
      if (name === 'catchResult' && !record.source_complete) {
        // The additional assignment has its own result and abrupt exits.
        assert(record.source_failure?.call_reference, label);
        continue;
      }
      if (name === 'selectedUpdateCatch') {
        // The original handler observes a different state from the callee
        // getter and from the selected property update.
        assert.equal(record.source_status, 3, label);
        assert(record.source_failure?.call_reference, label);
        continue;
      }
      assert.equal(record.source_complete, true, label);
      const file = join(output, record.source);
      execFileSync(process.execPath, ['--check', file]);
      const recovered = await import(pathToFileURL(file));
      for (const value of inputs) {
        const selected = name.startsWith('selected');
        const capturedBase = name === 'capturedBase';
        const failures = selected ? [...faults, 'choose', 'arm'] :
          capturedBase ? [...faults, 'before', 'base', 'end'] : faults;
        for (const fault of failures) {
          for (const branch of selected || capturedBase ? [false, true] : [true]) {
            const actual = await observe(recovered, name, value, fault, branch);
            assert.deepEqual(actual, await observe(original, name, value, fault, branch),
              `${label}/${String(value)}/${fault}/${branch}`);
            if (capturedBase && branch && fault === 'normal') {
              const result = typeof value === 'bigint' ? value + 1n : Number(value) + 1;
              assert.deepEqual(actual.events.map(([event]) => event),
                ['before', 'callee', 'base', 'get', 'convert', 'set', 'invoke', 'end']);
              assert.deepEqual(actual.events[6], ['invoke', true, ['value', result]]);
            }
            comparisons++;
          }
        }
      }
    }
  }
  await checkUpdateReceivers();
  await checkSelectedUpdateOperands();
} finally {
  rmSync(root, {recursive: true, force: true});
}
console.log(JSON.stringify({comparisons}));
