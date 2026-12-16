// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, compiler, build = tmpdir()] = process.argv.slice(2);
const directory = mkdtempSync(join(build, 'abcd-literal-member-receiver-'));

async function compareLiteralMemberReceivers() {
  const field = 'maker.make(input.flag ? {mode: "left"} : {mode: "right"})';
  const array = `[input.first, input.second, ${field}]`;
  const cases = {
    array: `return target.finish(${array}.complete('tail'));`,
    computed: `return target.finish(${array}[input.key]('tail'));`,
    object: `return target.finish(({first: input.first, second: input.second, item: ${field}}).complete('tail'));`,
    observed: `const saved = ${array}; return target.finish(saved.complete('tail'), saved);`,
  };
  const observe = (run, flag, replace, fault) => {
    const events = [];
    const marker = new Error(fault);
    const at = (name, value) => {
      events.push(name);
      if (name === fault) throw marker;
      return value;
    };
    let actualReceiver;
    const target = {get finish() {
      return at('outer lookup', function(value, extra) {
        assert.equal(this, target);
        if (extra) assert.equal(extra, actualReceiver);
        return at('outer invoke', value);
      });
    }};
    const input = {
      get first() {
        if (replace) Object.defineProperty(target, 'finish', {value: () => at('late lookup', 'late')});
        return at('first', 10);
      },
      get second() { return at('second', 20); },
      get flag() { return at('select', flag); },
      get key() { return at('member key', 'complete'); },
    };
    const maker = {get make() {
      return at('builder lookup', function(options) {
        assert.equal(this, maker);
        return at('builder invoke', options.mode);
      });
    }};
    Object.defineProperty(Object.prototype, 'complete', {configurable: true, get() {
      actualReceiver = this;
      return at('receiver lookup', function(tail) {
        assert.equal(this, actualReceiver);
        return at('receiver invoke', [Object.values(this), tail]);
      });
    }});
    try {
      return {events, value: run(target, input, maker)};
    } catch (error) {
      assert.equal(error, marker);
      return {events, thrown: fault};
    } finally {
      delete Object.prototype.complete;
    }
  };
  const load = async body => (await import(`data:text/javascript,${encodeURIComponent(body)}`)).run;
  const declaration = body => `export function run(target, input, maker) { ${body} }`;
  const originalOrder = await load(declaration(cases.array));
  const lateLookup = await load(declaration(`const saved = ${array}; return target.finish(saved.complete('tail'));`));
  assert.notDeepEqual(observe(originalOrder, true, true, ''), observe(lateLookup, true, true, ''));
  let comparisons = 0;
  for (const [name, body] of Object.entries(cases)) {
    const source = declaration(body);
    const original = await load(source);
    const input = join(directory, `literal-receiver-${name}.js`);
    writeFileSync(input, source);
    for (const level of [0, 1, 2]) {
      const label = `literal-receiver-${name}-O${level}`;
      const output = join(directory, label);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--target-api-version=18',
        `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const row = records.find(record => record.source_status !== 2);
      assert.ok(row?.source_complete, `${label} ${JSON.stringify(row?.source_failure)}`);
      const recovered = (await import(pathToFileURL(join(output, row.source)))).run;
      for (const flag of [false, true]) for (const replace of [false, true]) {
        const expected = observe(original, flag, replace, '');
        for (const fault of ['', ...expected.events]) {
          assert.deepEqual(observe(recovered, flag, replace, fault), observe(original, flag, replace, fault),
            `${label}/${flag}/${replace}/${fault}`);
          ++comparisons;
        }
      }
    }
  }
  return comparisons;
}

async function compareCheckedReceivers() {
  const elements = '[input.a, input.b, input.c]';
  const argument = 'cell.capture.state.valueOf()';
  const forms = {
    array: `return ${elements}.scan(${argument});`,
    computed: `return ${elements}[input.key](${argument});`,
    object: `return ({a: input.a, b: input.b, c: input.c}).scan(${argument});`,
    spread: `return [input.a, ...input.more, input.c].scan(${argument});`,
    nested: `return input.finish(${elements}.scan(${argument}));`,
    observed: `const saved = ${elements}; input.observe(saved); return saved.scan(${argument});`,
  };
  const source = (body, async = true) => `export function factory(expose, input) {
    const run = ${async ? 'async ' : ''}() => {
      try { ${body} } catch (error) { return input.caught(error); }
    };
    expose(run);
    let cell = input;
    return run;
  }`;
  const load = async text => (await import(`data:text/javascript,${encodeURIComponent(text)}`)).factory;
  const observe = async (factory, initialized, fault, replace) => {
    const events = [];
    const marker = {};
    let receiver, saved, early;
    const at = (event, value) => {
      events.push(event);
      if (event === fault) throw marker;
      return value;
    };
    const value = {get valueOf() { return at('conversion lookup', function() {
      assert.equal(this, value);
      if (replace) Object.defineProperty(receiver, 'scan', {value: () => at('late lookup')});
      return at('conversion call', 19);
    }); }};
    const input = {
      get a() { return at('a', 3); }, get b() { return at('b', 5); }, get c() { return at('c', 7); },
      get key() { return at('computed key', 'scan'); },
      get more() { return at('spread source', (function* () { yield at('spread next', 13); })()); },
      get capture() { return at('capture read', {get state() { return at('state read', value); }}); },
      get finish() { return at('outer lookup', function(result) {
        assert.equal(this, input);
        return at('outer call', result);
      }); },
      observe(array) { saved = array; array[0] = 11; at('independent observation'); },
      caught(error) {
        assert.ok(error === marker || error instanceof ReferenceError, String(error));
        return at(error === marker ? 'caught marker' : 'caught TDZ', null);
      },
    };
    Object.defineProperty(Object.prototype, 'scan', {configurable: true, get() {
      receiver = this;
      return at('literal lookup', function(input) {
        assert.equal(this, receiver);
        if (saved) assert.equal(this, saved);
        return at('literal call', [Object.values(this), input]);
      });
    }});
    try {
      const run = factory(fn => { if (!initialized) early = fn(); }, input);
      return {events, value: await (initialized ? run() : early)};
    } finally {
      delete Object.prototype.scan;
    }
  };
  const original = await load(source(forms.array));
  const reordered = await load(source(`const literal = ${elements}; const value = ${argument}; return literal.scan(value);`));
  assert.notDeepEqual(await observe(original, true), await observe(reordered, true));
  assert.deepEqual((await observe(original, false)).events, ['a', 'b', 'c', 'literal lookup', 'caught TDZ']);

  let comparisons = 0;
  for (const [name, body] of [...Object.entries(forms), ['synchronous', forms.array]]) {
    const text = source(body, name !== 'synchronous');
    const expected = await load(text);
    const path = join(directory, `checked-${name}.js`);
    writeFileSync(path, text);
    for (const opt of [0, 1, 2]) {
      const out = join(directory, `checked-${name}-O${opt}`);
      const abc = `${out}.abc`;
      execFileSync(compiler, ['--module', '--merge-abc', '--target-api-version=24',
        `--opt-level=${opt}`, `--output=${abc}`, path]);
      execFileSync(engine, [abc, out, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(out, 'manifest.json'), 'utf8'));
      const row = records.find(record => record.source_status !== 2);
      assert.ok(row?.source_complete, `${out} ${JSON.stringify(row?.source_failure)}`);
      const actual = await load(readFileSync(join(out, row.source), 'utf8'));
      for (const initialized of [false, true]) {
        const trace = await observe(expected, initialized);
        for (const fault of [undefined, ...trace.events.filter(event => !event.startsWith('caught'))]) {
          for (const replace of [false, true]) {
            assert.deepEqual(await observe(actual, initialized, fault, replace),
              await observe(expected, initialized, fault, replace), `${out}/${initialized}/${fault}/${replace}`);
            ++comparisons;
          }
        }
      }
    }
  }
  return comparisons;
}

async function compareSpreadReceiverCursors() {
  const cases = {
    privateCursor: `const values = [...input.items];
      return values.scan(input.section?.index ?? -input.fallback);`,
    explicitLength: `const values = [...input.items];
      return values.scan(input.section?.index ?? values.length);`,
    observedLength: `const values = [...input.items];
      input.observe(values.length);
      return values[input.key](input.section?.index ?? -input.fallback);`,
    spreadAndAppend: `const values = [...input.items, input.last];
      return values.scan(input.section ? input.section.index : -input.fallback);`,
  };
  const observe = (run, value, fault) => {
    const events = [];
    const error = new Error(fault);
    const at = (event, data) => {
      events.push(event);
      if (event === fault) throw error;
      return data;
    };
    const items = {
      get [Symbol.iterator]() {
        return at('iterator lookup', function() {
          assert.equal(this, items);
          at('iterator call');
          let position = 0;
          return { next() { return at('iterator next', { value: 11, done: position++ !== 0 }); } };
        });
      },
    };
    let receiver;
    const input = {
      get items() { return at('iterable', items); },
      get last() { return at('last', 13); },
      get key() { return at('key', 'scan'); },
      get section() {
        if (receiver) Object.defineProperty(receiver, 'scan', {
          configurable: true, value() { assert.fail('method lookup repeated'); },
        });
        return at('section', value === undefined ? undefined : { get index() { return at('index', value); } });
      },
      get fallback() { return at('fallback', { valueOf() { return at('negation', 3); } }); },
      observe(length) { assert.equal(length, 1); at('observe length'); },
    };
    Object.defineProperty(Array.prototype, 'scan', { configurable: true, get() {
      receiver = this;
      this.push(17);
      return at('lookup scan', function(index) {
        assert.equal(this, receiver);
        return at('call scan', [Array.from(this), index]);
      });
    }});
    try { return { events, value: run(input) }; }
    catch (exception) {
      assert.equal(exception, error);
      return { events, thrown: fault };
    } finally { delete Array.prototype.scan; }
  };
  let comparisons = 0;
  for (const [name, body] of Object.entries(cases)) {
    const path = join(directory, `${name}.mjs`);
    writeFileSync(path, `export function run(input) { ${body} }`);
    const original = (await import(pathToFileURL(path))).run;
    if (name === 'explicitLength') assert.equal(observe(original, undefined, '').value[1], 2);
    for (const api of [18, 24]) for (const opt of [0, 1, 2]) {
      const output = join(directory, `${name}-${api}-O${opt}`);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', `--target-api-version=${api}`,
        `--opt-level=${opt}`, `--output=${abc}`, path]);
      execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
      const { records } = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const row = records.find(record => record.source_status !== 2);
      assert.ok(row?.source_complete, `${output} ${JSON.stringify(row?.source_failure)}`);
      const recovered = (await import(pathToFileURL(join(output, row.source)))).run;
      for (const value of [undefined, null, 0, 5]) {
        const expected = observe(original, value, '');
        for (const fault of ['', ...new Set(expected.events)]) {
          assert.deepEqual(observe(recovered, value, fault), observe(original, value, fault),
            `${name}/${api}/O${opt}/${value}/${fault}`);
          ++comparisons;
        }
      }
    }
  }
  return comparisons;
}

try {
  const comparisons = await compareLiteralMemberReceivers();
  console.log(`Literal member receivers: ${comparisons} ordinary, ${await compareCheckedReceivers()} checked, and ${await compareSpreadReceiverCursors()} spread comparisons passed`);
} finally {
  rmSync(directory, {recursive: true, force: true});
}
