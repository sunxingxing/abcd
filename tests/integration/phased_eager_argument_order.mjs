// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import { execFileSync, spawnSync } from 'node:child_process';
import { mkdtempSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { join } from 'node:path';

const [engine, compiler, build] = process.argv.slice(2);
const argumentsText = `item.column ?? zero, item.row ?? zero,
  (item.column ?? zero) + item.area[zero], (item.row ?? zero) + item.area[one]`;
const invoke = `grids[item.page].markGridForRect(new RectItem(${argumentsText}), Status.OCCUPIED);`;
const late = `const saved = new RectItem(${argumentsText});
  grids[item.page].markGridForRect(saved, Status.OCCUPIED);`;
const variants = {
  caught: `const item = input; try { ${invoke} } catch (e) { grids.fail(e); }`,
  loop: `for (const item of input) { ${invoke} }`,
  conditional: `for (const item of input) { if (item.enabled) { ${invoke} } }`,
  late: `for (const item of input) { ${late} }`,
  plain: `const item = input; ${invoke}`,
};
const source = code => `export function run(grids, input, RectItem, Status) {
  let zero = 0, one = 1;
  ${code}
}`;
const load = async code => (await import('data:text/javascript;base64,' + Buffer.from(code).toString('base64'))).run;

function trace(run, loop, enabled, left, replace, failAt) {
  const events = [];
  const thrown = {};
  const event = (site, value) => {
    events.push(site);
    if (events.length === failAt) throw thrown;
    return value;
  };
  let constructors = 0, column = 0, row = 0, area = 0, changed = false;
  const grid = { get markGridForRect() {
    const method = changed ? 'replacement' : 'original';
    return event(`read ${method}`, function (rect, status) {
      assert.equal(this, grid);
      event(`call ${method}`);
      assert.equal(status, constructors);
      events.push(rect.args);
    });
  }};
  const grids = {
    get 0() { return event('read grid', grid); },
    fail(error) { assert.equal(error, thrown); event('catch'); },
  };
  const item = {
    get enabled() { return event('enabled', enabled); },
    get page() { return event('page', 0); },
    get column() { return event(`column ${++column}`, column === 1 ? left : 3); },
    get row() { return event(`row ${++row}`, row === 1 ? 0 : undefined); },
    get area() {
      return event(`area ${++area}`, { get 0() { return event('width', 11); }, get 1() { return event('height', 13); } });
    },
  };
  function RectItem(...args) {
    assert.equal(new.target, RectItem);
    event('construct');
    ++constructors;
    this.args = args;
    if (replace) changed = true;
  }
  let fed = false;
  const items = { [Symbol.iterator]() {
    event('iterator');
    return {
      next() { if (fed) return event('exhaust', { done: true }); fed = true; return event('next', { value: item }); },
      return() { return event('close', {}); },
    };
  }};
  try { run(grids, loop ? items : item, RectItem, { get OCCUPIED() { return event('status', constructors); } }); }
  catch (error) { assert.equal(error, thrown); events.push('throws'); }
  return events;
}

async function checkNestedEarlierOperands(dir) {
  const resource = '{ id: 10, params: [] }';
  const index = '((host.current?.index ?? 1) - 1) % divisor';
  const element = `table[host.key()][${index}]`;
  const variants = {
    computedBase: `receiver.render(${resource}, "" + ${element} + "")`,
    multipleDepths: `receiver.render(${resource}, host.prefix + ${element})`,
    namedBase: `receiver.render(${resource}, "" + table.named[${index}])`,
    firstArgument: `receiver.render(${element}, ${resource})`,
  };
  const wrap = (expression, local = '') => `export function run(receiver, host, table, divisor) {
    ${local}
    try { host.result = ${expression}; } catch (error) { host.fail(error); }
  }`;
  function observe(run, model, failAt) {
    const trace = [];
    const injected = new Error('evaluation order');
    let returned;
    const event = (label, value) => {
      trace.push(label);
      if (trace.length === failAt) throw injected;
      return value;
    };
    const entries = {
      get 0() { return event('first element', 'zero'); },
      get 1() { return event('second element', 'one'); },
    };
    const table = {get named() { return event('read table base', entries); }};
    const receiver = {get render() {
      return event('read method', function (...args) {
        assert.equal(this, receiver);
        return event('invoke', args);
      });
    }};
    const host = {
      get prefix() { return event('read prefix', 'item:'); },
      key() {
        Object.defineProperty(receiver, 'render', {value: () => assert.fail('method read twice')});
        return event('compute key', 'named');
      },
      get current() {
        return event('read guard', model && {get index() { return event('read index', 2); }});
      },
      set result(value) { event('store result'); returned = value; },
      fail(error) { trace.push(error === injected ? 'catch injected' : `catch ${error.name}`); },
    };
    run(receiver, host, table, 3);
    return { trace, returned };
  }
  let checked = 0;
  for (const [name, expression] of Object.entries(variants)) {
    const input = join(dir, `${name}.js`);
    const original = wrap(expression);
    writeFileSync(input, original);
    const expected = await load(original);
    for (const api of [18, 24]) for (const level of [0, 2]) {
      const output = join(dir, `${name}-${api}-O${level}`);
      const abc = `${output}.abc`;
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', `--target-api-version=${api}`,
        `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--debug-artifacts', '--workers', '8']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      assert.ok(record?.source_complete, `${name}/${api}/O${level}: ${JSON.stringify(record?.source_failure)}`);
      const restored = await load(readFileSync(join(output, record.source), 'utf8'));
      for (const model of [true, false]) {
        for (let fault = 0; fault <= observe(expected, model, 0).trace.length; ++fault) {
          assert.deepEqual(observe(restored, model, fault), observe(expected, model, fault),
            `${name}/${api}/O${level}/${model}/${fault}`);
          ++checked;
        }
      }
    }
  }
  // Moving the base's save into the key would read `saved` too early.
  const misplaced = await load(wrap(
    `receiver.render(${resource}, saved[(saved = table[host.key()], ${index})])`, 'let saved;'));
  assert.equal(observe(misplaced, true, 0).trace.at(-1), 'catch TypeError');
  return checked;
}

async function checkGuardedCallPrefixes(dir) {
  const selections = {
    nullish: 'options.count ?? 0',
    optional: 'options.box?.count ?? 0',
    logical: 'options.choice && options.count',
    conditional: 'options.choice ? options.count : 0',
  };
  const factory = async code => (await import('data:text/javascript;base64,' +
    Buffer.from(code).toString('base64'))).create;
  function observe(create, early, choice, count, replace, fault) {
    const events = [];
    const thrown = {};
    const event = (label, value) => {
      events.push(label);
      if (events.length === fault) throw thrown;
      return value;
    };
    const send = function (...args) {
      assert.equal(this, owner);
      return event('call original', args);
    };
    const owner = {get send() { return event('read method', send); }};
    const options = {
      get head() { return event('read head', 'head'); },
      get choice() { return event('read choice', choice); },
      get count() { return event('read count', count); },
      get box() { return event('read box', choice ? {get count() { return event('read nested count', count); }} : null); },
      get text() {
        if (replace) Object.defineProperty(owner, 'send', {value: () => assert.fail('method read again')});
        return event('read text', choice ? 'test' : undefined);
      },
      capture(error) {
        events.push(error === thrown ? 'catch injected' : `catch ${error.name}`);
        return 'caught';
      },
    };
    let earlyResult;
    const run = create(owner, callback => { if (early) earlyResult = callback(options); }, 'tag', 'flavor');
    return {events, early: earlyResult, result: early ? undefined : run(options)};
  }
  let comparisons = 0;
  for (const [name, selection] of Object.entries(selections)) {
    const code = `export function create(owner, expose, key, type, source) {
      function run(options) {
        try {
          let count;
          return owner.send(tag, flavor, options.head, count = ${selection},
            Boolean(options.count > (options.text ?? "").length));
        } catch (error) { return options.capture(error); }
      }
      expose(run);
      let tag = key;
      let flavor = type;
      return run;
    }`;
    const input = join(dir, `guarded-${name}.js`);
    writeFileSync(input, code);
    const original = await factory(code);
    assert.deepEqual(observe(original, true, true, 6, true, 0).events, ['read method', 'catch ReferenceError']);
    for (const api of [18, 24]) for (const level of [0, 2]) {
      const output = join(dir, `guarded-${name}-${api}-O${level}`);
      const abc = `${output}.abc`;
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', `--target-api-version=${api}`,
        `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--debug-artifacts', '--workers', '8']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      assert.ok(record?.source_complete, `${name}/${api}/O${level}: ${JSON.stringify(record?.source_failure)}`);
      const restored = await factory(readFileSync(join(output, record.source), 'utf8'));
      for (const early of [false, true]) for (const choice of [false, true]) {
        for (const count of [null, undefined, 0, 6]) for (const replace of [false, true]) {
          const normal = observe(original, early, choice, count, replace, 0);
          for (let fault = 0; fault <= normal.events.length; ++fault) {
            assert.deepEqual(observe(restored, early, choice, count, replace, fault),
              observe(original, early, choice, count, replace, fault),
              `${name}/${api}/O${level}/${early}/${choice}/${count}/${replace}/${fault}`);
            ++comparisons;
          }
        }
      }
    }
  }
  return comparisons;
}

async function checkLiteralPredicateArguments(dir) {
  const variants = [
    ['literalPredicate', 'input.describe({items: []}) ?? ""', true],
    ['optionalLiteralPredicate', 'input.describe({items: []})?.label ?? ""', true],
    ['independentPredicateRead', '(input.first, input.describe({items: []})) ?? ""', false],
  ];
  function observe(run, value, replace, fault) {
    const events = [];
    const marker = {};
    const log = (label, result) => {
      events.push(label);
      if (events.length === fault) throw marker;
      return result;
    };
    const owner = {get send() { return log('read method', function (...args) {
      assert.equal(this, owner);
      return log('invoke method', args);
    }); }};
    const descriptor = {
      get label() { return log('label', 'chosen'); },
      [Symbol.toPrimitive]() { return log('coerce', 'object'); },
    };
    const input = {
      get capture() { return log('capture', 'before arguments'); },
      get key() { return log('key', 'first'); },
      get first() {
        if (replace) Object.defineProperty(owner, 'send', {configurable: true, value() { assert.fail('method read again'); }});
        return log('first', 1);
      },
      get id() { return log('id', 'second'); },
      get head() { return log('head', 'start:'); },
      get tail() { return log('tail', ':end'); },
      get last() { return log('last', 'third'); },
      get describe() { return log('read describe', function (option) {
        assert.equal(this, input);
        assert.deepEqual(option, {items: []});
        return log('describe', value === 'descriptor' ? descriptor : value);
      }); },
      report(error, saved) { return log(error === marker ? 'catch injected' : `catch ${error.name}`, {saved}); },
    };
    function Make(...args) {
      assert.equal(new.target, Make);
      this.args = log(`new ${args[0]}`, args);
    }
    try {
      const returned = run(owner, input, Make);
      return {events, returned: Array.isArray(returned) ? returned.map(item => item.args) : returned};
    } catch (error) {
      assert.equal(error, marker);
      return {events, thrown: true};
    }
  }
  let comparisons = 0;
  for (const [name, selection, protectedScope] of variants) {
    const body = `return owner.send(new Make(input.key, input.first),
      new Make(input.id, input.head + (${selection}) + input.tail), new Make(input.last));`;
    const scoped = protectedScope ? `let saved; try { saved = input.capture; ${body} }
      catch (error) { return input.report(error, saved); }` : body;
    const code = `export function run(owner, input, Make) { ${scoped} }`;
    const input = join(dir, `${name}.js`);
    writeFileSync(input, code);
    const original = await load(code);
    for (const api of [18, 24]) for (const level of [0, 2]) {
      const output = join(dir, `${name}-${api}-O${level}`);
      const abc = `${output}.abc`;
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', `--target-api-version=${api}`,
        `--opt-level=${level}`, `--output=${abc}`, input]);
      const args = [abc, output, '--debug-artifacts', '--workers', '8'];
      if (protectedScope) execFileSync(engine, args);
      else assert.equal(spawnSync(engine, args).error, undefined);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      // An independent read between operands has its own evaluation point.
      // A later recovery can retain it when it proves the original order.
      if (!protectedScope && record?.source_status === 3) {
        assert.ok(record.source_failure.causes.some(cause => cause.domain === 'abcd::source::CallReferenceError'));
        continue;
      }
      assert.ok(record?.source_complete, `${name}/${api}/O${level}: ${JSON.stringify(record?.source_failure)}`);
      const restored = await load(readFileSync(join(output, record.source), 'utf8'));
      for (const value of [null, undefined, 0, 'descriptor']) for (const replace of [false, true]) {
        const normal = observe(original, value, replace, 0);
        for (let fault = 0; fault <= normal.events.length; ++fault) {
          assert.deepEqual(observe(restored, value, replace, fault), observe(original, value, replace, fault),
            `${name}/${api}/O${level}/${value}/${replace}/${fault}`);
          ++comparisons;
        }
      }
    }
  }
  return comparisons;
}

async function checkNestedPredicateArguments(dir) {
  const selected = (index) => `state.pick(${index})?.view ?? state.fallback(${index})`;
  const constructed = (index) => `new Panel(${selected(index)}, ${index}).result()`;
  const argumentsFor = (count, make) => Array.from({length: count}, (_, index) => make(index)).join(', ');
  const calls = {
    two: argumentsFor(2, constructed),
    three: argumentsFor(3, constructed),
    range: argumentsFor(11, constructed),
    mixed: argumentsFor(6, index => index % 2 ? `state.pass(${index})` : constructed(index)),
    directValues: argumentsFor(6, selected),
    outsideEffect: argumentsFor(4, index => index === 2
      ? `(state.touch(), ${constructed(index)})` : constructed(index)),
    innerReference: argumentsFor(3, index => `receiver.transform(${constructed(index)})`),
  };

  function observe(run, mode, replace, failAt) {
    const events = [], thrown = {};
    let replacement = false;
    const event = (name) => {
      events.push(name);
      if (events.length === failAt) throw thrown;
    };
    const receiver = {
      get finalize() {
        const selected = replacement ? 'replacement' : 'original';
        event(`read ${selected}`);
        return function (...values) {
          assert.equal(this, receiver);
          event(`invoke ${selected}`);
          return values;
        };
      },
      transform(value) { assert.equal(this, receiver); event('transform'); return value; },
    };
    const state = {
      pick(index) {
        assert.equal(this, state);
        event(`pick ${index}`);
        if (replace) replacement = true;
        if ((index + mode) % 3 === 0) return index % 2 ? undefined : null;
        return { get view() { event(`view ${index}`); return (index + mode) % 3 === 1 ? false : index; } };
      },
      fallback(index) { assert.equal(this, state); event(`fallback ${index}`); return -index; },
      pass(index) { assert.equal(this, state); event(`pass ${index}`); return index; },
      touch() { assert.equal(this, state); event('independent effect'); },
    };
    function Panel(value, index) {
      assert.equal(new.target, Panel);
      event(`construct ${index}`);
      Object.defineProperty(this, 'result', {get() {
        event(`read result ${index}`);
        return function () {
          assert.equal(this instanceof Panel, true);
          event(`invoke result ${index}`);
          return value;
        };
      }});
    }
    const value = run(receiver, state, Panel);
    if (failAt) assert.equal(value, thrown);
    return {events, value: value === thrown ? 'caught' : value};
  }

  let comparisons = 0;
  for (const [name, args] of Object.entries(calls)) {
    const code = `export function run(receiver, state, Panel) {
      try { return receiver.finalize(${args}); } catch (error) { return error; }
    }`;
    const original = await load(code);
    const file = join(dir, `nested-predicate-${name}.js`);
    writeFileSync(file, code);
    for (const api of [18, 24]) for (const level of [0, 2]) {
      const label = `${name}-${api}-O${level}`;
      const output = join(dir, `nested-predicate-${label}`);
      const abc = `${output}.abc`;
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', `--target-api-version=${api}`,
        `--opt-level=${level}`, `--output=${abc}`, file]);
      const exported = spawnSync(engine, [abc, output, '--debug-artifacts', '--workers', '8']);
      assert.ifError(exported.error);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      if ((name === 'outsideEffect' || name === 'innerReference') && record?.source_status === 3) {
        assert.ok(record.source_failure.causes.some(cause => cause.domain === 'abcd::source::CallReferenceError'), label);
        continue;
      }
      assert.ok(record?.source_complete, `${label}: ${JSON.stringify(record?.source_failure)}`);
      assert.equal(exported.status, 0, label);
      const recovered = await load(readFileSync(join(output, record.source), 'utf8'));
      for (const mode of [0, 1, 2]) for (const replace of [false, true]) {
        const normal = observe(original, mode, replace, 0);
        for (let failAt = 0; failAt <= normal.events.length; ++failAt) {
          assert.deepEqual(observe(recovered, mode, replace, failAt), observe(original, mode, replace, failAt), label);
          ++comparisons;
        }
      }
    }
  }
  return comparisons;
}

async function checkNestedGuardedReceivers(dir) {
  const loadClass = async text => (await import('data:text/javascript;base64,' +
    Buffer.from(text).toString('base64'))).Reader;
  function observe(Reader, value, fault) {
    const events = [];
    const failure = {};
    const event = (key, result) => {
      events.push(key);
      if (events.length === fault) throw failure;
      return result;
    };
    const output = [];
    const sink = {get add() {
      return event('lookup', function (entry) {
        assert.equal(this, sink);
        output.push(event('original', entry.args));
      });
    }};
    const item = {
      get left() { return event('left', value); },
      get middle() {
        Object.defineProperty(sink, 'add', {value: entry => output.push(event('replacement', entry.args))});
        return event('middle', value);
      },
      get right() { return event('right', value); },
    };
    for (const key of ['first', 'second']) {
      Object.defineProperty(Reader, key, {configurable: true, get() {
        return event(key, function (arg) {
          assert.equal(this, Reader);
          return event('invoke ' + key, arg === item ? 'row' : arg);
        });
      }});
    }
    try { new Reader().run([item], sink); }
    catch (error) { assert.equal(error, failure); events.push('caught'); }
    return {events, output};
  }
  let comparisons = 0;
  for (const form of ['direct', 'copy', 'late']) {
    const arg = form === 'copy' ? 'alias' : 'row';
    const entry = `new Entry(1, row.left ?? 2, Reader.first(${arg}), Reader.second(row.middle ?? 3), row.right ?? 4)`;
    const text = `export class Entry {constructor(...args) {this.args = args;}}
      export class Reader {run(rows, sink) {
        for (const row of rows) {
          ${form === 'copy' ? 'const alias = row;' : ''}
          ${form === 'late' ? `const saved = ${entry}; sink.add(saved);` : `sink.add(${entry});`}
        }
      }}`;
    const original = await loadClass(text);
    const input = join(dir, `receiver-${form}.js`);
    writeFileSync(input, text);
    for (const api of [18, 24]) for (const level of [0, 2]) {
      const out = join(dir, `receiver-${form}-${api}-${level}`);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', `--target-api-version=${api}`,
        `--opt-level=${level}`, `--output=${out}.abc`, input]);
      execFileSync(engine, [`${out}.abc`, out, '--debug-artifacts', '--workers', '8']);
      const record = JSON.parse(readFileSync(join(out, 'manifest.json'))).records.at(-1);
      assert.ok(record.source_complete, out);
      const recovered = await loadClass(readFileSync(join(out, record.source), 'utf8'));
      for (const value of [null, undefined, 0, 9]) {
        const normal = observe(original, value, 0);
        assert.equal(normal.events.at(-1), form === 'late' ? 'replacement' : 'original');
        for (let fault = 0; fault <= normal.events.length; ++fault) {
          assert.deepEqual(observe(recovered, value, fault), observe(original, value, fault));
          ++comparisons;
        }
      }
    }
  }
  return comparisons;
}

const dir = mkdtempSync(join(build, 'phased-eager-argument-'));
try {
  let comparisons = 0;
  for (const [name, body] of Object.entries(variants)) {
    const code = source(body);
    const original = await load(code);
    const loop = name !== 'plain' && name !== 'caught';
    const file = join(dir, `${name}.js`);
    writeFileSync(file, code);
    for (const api of [18, 24]) for (const level of [0, 2]) {
      const output = join(dir, `${name}-${api}-O${level}`);
      const abc = `${output}.abc`;
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', `--target-api-version=${api}`,
        `--opt-level=${level}`, `--output=${abc}`, file]);
      execFileSync(engine, [abc, output, '--debug-artifacts', '--workers', '8']);
      const records = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8')).records.filter(row => row.source_status !== 2);
      assert.equal(records.length, 1);
      const [record] = records;
      assert.ok(record.source_complete, `${name}/${api}/O${level}: ${JSON.stringify(record.source_failure)}`);
      const restored = await load(readFileSync(join(output, record.source), 'utf8'));
      for (const enabled of [false, true]) for (const left of [null, undefined, 0, 4]) for (const replace of [false, true]) {
        const normal = trace(original, loop, enabled, left, replace, 0);
        for (let at = 0; at <= normal.length; ++at) {
          assert.deepEqual(trace(restored, loop, enabled, left, replace, at), trace(original, loop, enabled, left, replace, at));
          ++comparisons;
        }
      }
    }
  }
  const earlyRead = await load(source(variants.loop));
  const lateRead = await load(source(variants.late));
  assert.notDeepEqual(trace(earlyRead, true, true, 0, true, 0), trace(lateRead, true, true, 0, true, 0));
  console.log(JSON.stringify({ comparisons, guardedReceivers: await checkNestedGuardedReceivers(dir),
    nestedEarlierOperands: await checkNestedEarlierOperands(dir),
    guardedCallPrefixes: await checkGuardedCallPrefixes(dir), literalPredicateArguments: await checkLiteralPredicateArguments(dir),
    nestedPredicateArguments: await checkNestedPredicateArguments(dir) }));
} finally {
  rmSync(dir, { recursive: true, force: true });
}
