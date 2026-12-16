// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [structure, compiler] = process.argv.slice(2);
const root = mkdtempSync(join(process.cwd(), 'abcd-literal-member-update-'));
const inputs = [0, -0, NaN, '4', 3n, 2 ** 53, Symbol('invalid')];

function observeLiteralUpdate(module, value, fault) {
  const events = [];
  const failure = {};
  const event = (name, ...details) => {
    events.push([name, ...details]);
    if (fault === name) throw failure;
  };
  const operand = {[Symbol.toPrimitive](hint) { event('convert', hint); return value; }};
  const counter = label => ({
    get value() {
      event('get', label, this === (label === 'original' ? original : replacement));
      module.set(replacement);
      return operand;
    },
    set value(next) {
      event('set', label, this === (label === 'original' ? original : replacement), next);
      Object.defineProperty(owner, 'action', {value: invoke('replacement')});
    },
  });
  const original = counter('original');
  const replacement = counter('replacement');
  const invoke = label => function (data, tail) {
    const result = data.amount === operand ? 'unconverted' : data.amount;
    event('invoke', label, this === owner, result, tail);
    return result;
  };
  const owner = {
    get items() {
      event('spread');
      return { *[Symbol.iterator]() { event('iterate'); yield 2; event('finish'); } };
    },
    get action() { event('callee'); return invoke('original'); },
    key() { event('key', this === owner); module.set(replacement); return 'value'; },
    tail() { event('tail', this === owner); return 7; },
  };
  module.set(original);
  try {
    const result = module.run(owner);
    return {events, value: Array.isArray(result) ? result.map(x => x === operand ? 'unconverted' : x) : result};
  }
  catch (error) { return {events, thrown: error === failure ? 'original failure' : error.constructor.name}; }
}

async function checkLiteralUpdates() {
  const fixtures = {
    spreadPostfix: 'return [...owner.items, shared.value++];',
    spreadComputed: 'return [...owner.items, shared[owner.key()]--];',
    spreadPrefix: 'return [...owner.items, ++shared.value];',
    spreadCompound: 'return [...owner.items, shared.value += 3];',
    spreadCaught: 'try { return [...owner.items, shared.value++, owner.tail()]; } catch (e) { return null; }',
    spreadSeparate: 'const old = shared.value; shared.value = old + 3; return [...owner.items, old];',
    compound: 'return owner.action({amount: shared.value += 3}, owner.tail());',
    computed: 'return owner.action({amount: shared[owner.key()] += 3}, owner.tail());',
    prefix: 'return owner.action({amount: ++shared.value}, owner.tail());',
    postfix: 'return owner.action({amount: shared.value++}, owner.tail());',
    separate: `const saved = shared.value;
      shared.value = saved + 3;
      return owner.action({amount: saved}, owner.tail());`,
  };
  let scenarios = 0;
  for (const [name, body] of Object.entries(fixtures)) {
    const source = `let shared; export function set(value) { shared = value; }
      export function run(owner) { ${body} }`;
    const original = await import('data:text/javascript,' + encodeURIComponent(source));
    const input = join(root, `literal-update-${name}.js`);
    writeFileSync(input, source);
    for (const api of [18, 24]) for (const level of [0, 1, 2]) {
      const label = `literal-update-${name}-API${api}-O${level}`;
      const out = join(root, label), abc = out + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', `--target-api-version=${api}`,
        `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(structure, [abc, out, '--debug-artifacts', '--workers', '8']);
      const {records} = JSON.parse(readFileSync(join(out, 'manifest.json'), 'utf8'));
      const record = records.find(r => r.source_status !== 2);
      assert.ok(record?.source_complete, `${label} ${JSON.stringify(record?.source_failure)}`);
      const recovered = await import(pathToFileURL(join(out, record.source)));
      const expected = observeLiteralUpdate(original, 5, 'none');
      const target = name === 'separate' || name === 'spreadSeparate' ? 'replacement' : 'original';
      assert.deepEqual(expected.events.filter(event => event[0] === 'set').map(event => event.slice(1, 3)), [[target, true]]);
      for (const value of inputs) {
        for (const fault of ['none', 'spread', 'iterate', 'finish', 'callee', 'key', 'get', 'convert', 'set', 'tail', 'invoke']) {
          assert.deepEqual(observeLiteralUpdate(recovered, value, fault),
            observeLiteralUpdate(original, value, fault), `${label}/${String(value)}/${fault}`);
          ++scenarios;
        }
      }
    }
  }
  console.log(`${scenarios} member update literal comparisons`);
}

async function checkSharedArguments() {
  const payload = '{ get tag() { return this.value; }, worker: () => 3, value: 1 }';
  const fixtures = {
    first: `const earlier = owner.tail(); let saved;
      return owner.action((saved = ${payload}, owner.observe(saved), owner.inspect(saved), saved), earlier);`,
    later: `let saved;
      return owner.action(owner.tail(), (saved = ${payload}, owner.observe(saved), saved));`,
    repeated: `let saved;
      return owner.action((saved = ${payload}, owner.observe(saved), saved), saved);`,
    nested: `let saved;
      return owner.action((saved = ${payload}, owner.observe(saved), saved), owner.inspect(saved));`,
    savedBeforeLookup: `const saved = ${payload};
      owner.observe(saved);
      return owner.action(saved, owner.tail());`,
  };
  function observe(run, replace, failAt) {
    const events = [];
    const failure = {};
    let observed;
    const step = (...entry) => {
      events.push(entry);
      if (events.length === failAt) throw failure;
    };
    const target = version => function (...args) {
      step('invoke', version, this === owner);
      return args.map(arg => {
        if (typeof arg !== 'object') return arg;
        return [arg === observed, arg.tag, arg.worker(), Object.keys(arg)];
      });
    };
    const owner = {
      get action() { step('lookup'); return target('original'); },
      tail() { step('earlier argument'); return 42; },
      observe(arg) {
        step('observe', this === owner, arg.tag);
        observed = arg;
        arg.value = 9;
        if (replace) Object.defineProperty(owner, 'action', {value: target('replacement')});
      },
      inspect(arg) { step('inspect', this === owner, arg === observed, arg.tag); return arg; },
    };
    try { return {events, value: run(owner)}; }
    catch (error) {
      assert.equal(error, failure);
      return {events, threw: true};
    }
  }
  let comparisons = 0;
  for (const [name, body] of Object.entries(fixtures)) {
    const source = `export function run(owner) { ${body} }`;
    const {run: original} = await import('data:text/javascript,' + encodeURIComponent(source));
    const input = join(root, `shared-argument-${name}.js`);
    writeFileSync(input, source);
    for (const level of [0, 1, 2]) {
      const output = join(root, `shared-argument-${name}-O${level}`), abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=18',
        `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(structure, [abc, output, '--debug-artifacts', '--workers', '8']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      assert.ok(record?.source_complete, `${name}/O${level} ${JSON.stringify(record?.source_failure)}`);
      const {run: actual} = await import(pathToFileURL(join(output, record.source)));
      for (const replace of [false, true]) {
        const expected = observe(original, replace, 0);
        const invoke = expected.events.find(event => event[0] === 'invoke');
        assert.equal(invoke[1], replace && name === 'savedBeforeLookup' ? 'replacement' : 'original');
        for (let failAt = 0; failAt <= expected.events.length; ++failAt) {
          assert.deepEqual(observe(actual, replace, failAt), observe(original, replace, failAt), `${name}/O${level}/${failAt}`);
          ++comparisons;
        }
      }
    }
  }
  console.log(`${comparisons} shared argument identity and effect-order comparisons`);
}

try {
  await checkLiteralUpdates();
  await checkSharedArguments();
} finally {
  rmSync(root, {recursive: true, force: true});
}
