// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {dirname, join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [structure, compiler, semantic] = process.argv.slice(2);
const root = mkdtempSync(join(tmpdir(), 'abcd-reference-prefix-'));
const tests = ['a', 'b', 'c', 'd'].map(key => `(input.read()?.${key} ?? 0) <= 0`);
const cases = [
  {name: 'right', predicate: `input.leading || ${tests[0]}`},
  {name: 'left', predicate: `${tests[0]} || input.leading`},
  {name: 'and-shared-default', predicate: `input.leading && input.ready && ${tests[0]}`, arms: '100 : 185'},
  {name: 'and-retained-nullish', predicate: '(input.leading && (input.read()?.a ?? 0)) <= 0'},
  {name: 'and-effectful-fallback', predicate: `input.leading && ${tests[0]}`},
  {name: 'or', predicate: tests.join(' || ')},
  {name: 'and', predicate: tests.join(' && ')},
  {name: 'computed', predicate: tests.slice(0, 2).join(' || '), callee: 'widget[input.key]'},
  {name: 'closure', predicate: tests.slice(0, 3).join(' || '), deferred: true},
  {name: 'right-call', predicate: 'input.leading && input.accept(input.read()?.a ?? 0)'},
  {name: 'right-call-two-inputs', predicate: 'input.leading && input.accept(input.read()?.a ?? 0, input.read()?.b ?? 0)'},
  {name: 'right-computed-call', predicate: 'input.leading && input[input.innerKey](input.read()?.a ?? 0, input.read()?.b ?? 0)'},
  {name: 'right-call-closure', predicate: 'input.leading && input.accept(input.read()?.a ?? 0, input.read()?.b ?? 0)', deferred: true},
  {name: 'right-call-three-levels', predicate: `input.leading && input.accept(
    input.ready && input.accept(input.read()?.a ?? 0, input.read()?.b ?? 0) ? input.yes : input.no,
    input.read()?.c ?? 0)`},
];

function observe(run, values, fault, deferred) {
  const events = [];
  const widget = {};
  const marker = new Error('original');
  const step = event => {
    events.push(event);
    if (fault === event) throw marker;
  };
  Object.defineProperty(widget, 'render', {configurable: true, get() {
    step('callee');
    if (fault === 'noncallable') return 5;
    return function (value, tail) {
      assert.equal(this, widget);
      step('call');
      return [value, tail];
    };
  }});
  let index = 0;
  const input = {
    read() {
      assert.equal(this, input);
      const value = values[index++];
      step(`read ${index}`);
      if (fault === 'replace') Object.defineProperty(widget, 'render', {value() { step('replacement'); }});
      if (fault === 'replace inner') Object.defineProperty(input, 'accept', {value() { step('inner replacement'); }});
      if (value === null || value === undefined) return value;
      const source = {};
      for (const key of ['a', 'b', 'c', 'd']) Object.defineProperty(source, key, {get() {
        step(`get ${key}`);
        if (value === 'undefined property') return undefined;
        return {[Symbol.toPrimitive]() { step(`coerce ${key}`); return value; }};
      }});
      return source;
    },
    get leading() { step('leading'); return values[4] ?? (values[0] === 0); },
    get ready() { step('ready'); return values[1] !== 1; },
    get accept() {
      step('inner callee');
      return function (left, right) {
        assert.equal(this, input);
        step('inner call');
        return left <= 0 && (right === undefined || right <= 0);
      };
    },
    get innerKey() { step('inner key'); return 'accept'; },
    get key() { step('key'); return 'render'; },
    get yes() { step('yes'); return 'selected'; },
    get no() { step('no'); return 'fallback'; },
    get tail() { step('tail'); return 17; },
  };
  try {
    const result = run(widget, input);
    return {events, result: deferred ? result() : result};
  } catch (error) {
    if (error === marker || error instanceof TypeError)
      return {events, error: error === marker ? 'original' : error.name};
    throw error;
  }
}

// The import has a VM-only TDZ guard before the first source observation.
// The call's Reference must already be acquired when the import is read.
async function observeImport(run, bind, value, fault) {
  const events = [];
  const marker = new Error('marker');
  const step = event => { events.push(event); if (fault === event) throw marker; };
  const payload = {[Symbol.toPrimitive]() { step('coerce'); return 7; }};
  const logger = {
    get method() { step('method'); return 'emit'; },
    key() { step('key'); return 'state'; },
    tail() { step('tail'); return 1; },
  };
  const argument = {
    get state() {
      step('state');
      Object.defineProperty(logger, 'emit', {value() { step('replacement'); }});
      bind({get other() { step('other from new binding'); return 'updated'; }});
      return payload;
    },
  };
  Object.defineProperty(logger, 'emit', {configurable: true, get() {
    step('callee');
    bind(value === 'object' ? argument : value);
    if (fault === 'noncallable') return 5;
    return function (...args) {
      step('call');
      return [this === logger, args.map(arg => arg === payload ? 'payload' : arg)];
    };
  }});
  bind(null);
  try {
    const result = await run(logger);
    return {events, result: result === marker ? 'caught marker' : result instanceof Error ? result.name : result};
  } catch (error) {
    return {events, error: error === marker ? 'marker' : error.name};
  }
}

async function checkImportArguments() {
  const dependency = 'export let settings; export function bind(value) { settings = value; }';
  const importFile = 'guarded-settings.mjs';
  const {bind: bindOriginal} = await import(pathToFileURL(writeDependency(root)));
  function writeDependency(directory) {
    const file = join(directory, importFile);
    writeFileSync(file, dependency);
    return file;
  }
  const bodies = [
    'return log.emit(settings?.state);',
    'return log.emit("state=" + settings?.state);',
    'return log[log.method](settings?.[log.key()], log.tail());',
    'return log.emit(settings?.state, settings?.other);',
    'try { return log.emit(settings?.state); } catch (error) { return error; }',
  ];
  for (const [index, body] of bodies.entries()) {
    const source = join(root, `import-argument-${index}.mjs`);
    writeFileSync(source, `import {settings} from './${importFile}';\nexport function run(log) { ${body} }`);
    const {run: original} = await import(pathToFileURL(source));
    for (const api of [12, 18]) for (const level of [0, 2]) {
      const label = `import-argument-${index}-${api}-O${level}`;
      const output = join(root, label);
      const abc = `${output}.abc`;
      const options = ['--module', '--merge-abc', '--extension=js', `--target-api-version=${api}`, `--opt-level=${level}`];
      execFileSync(compiler, [...options, `--output=${abc}`, source]);
      execFileSync(structure, [abc, output, '--value-source']);
      const manifest = JSON.parse(readFileSync(join(output, 'manifest.json')));
      const record = manifest.records.find(entry => entry.source_status !== 2);
      assert.ok(record?.source_complete, `${label} ${JSON.stringify(record?.source_failure)}`);
      const emitted = join(output, record.source);
      const {bind} = await import(pathToFileURL(writeDependency(dirname(emitted))));
      const {run} = await import(pathToFileURL(emitted));
      // The SDK parser expects an identifier for this export alias. Node
      // executes the raw generated ESM above, including its quoted alias.
      const recompilable = join(dirname(emitted), 'recompile.mjs');
      writeFileSync(recompilable, readFileSync(emitted, 'utf8').replace(/\bas "run"(?=\s*})/g, 'as run'));
      execFileSync(compiler, [...options, `--output=${output}-again.abc`, recompilable]);
      for (const value of [null, undefined, false, 'object'])
        for (const fault of [undefined, 'method', 'callee', 'key', 'state', 'coerce', 'tail', 'noncallable', 'call'])
          assert.deepEqual(await observeImport(run, bind, value, fault),
            await observeImport(original, bindOriginal, value, fault), `${label} ${value} ${fault}`);
    }
  }
}

function observeSelectionChain(run, missingAt, missing, fault, retained = false) {
  const events = [];
  const abrupt = new Error('original');
  const step = event => {
    events.push(event);
    if (event === fault) throw abrupt;
  };
  const target = {};
  const probe = {
    method() { step('method'); return 'use'; },
    same(left, right, ...rest) {
      assert.equal(this, probe);
      if (rest.length) right = rest[0];
      step(right === null ? 'same null' : 'same undefined');
      return left === right;
    },
    get other() {
      step('test read');
      Object.defineProperty(target, 'use', {value() { step('replacement'); }});
    },
    first() { step('first key'); return 'value'; },
    second() { step('second key'); return 'value'; },
    third() { step('third key'); return 'value'; },
    get discardTest1() {
      step('first test prefix');
      Object.defineProperty(target, 'use', {value() { step('replacement'); }});
    },
    get discardTest2() { step('second test prefix'); },
    get discardTest3() { step('third test prefix'); },
    get discard1() { step('first arm prefix'); },
    get discard2() { step('second arm prefix'); },
    get discard3() { step('third arm prefix'); },
    get after() { step('last test prefix'); },
    leading() {
      step('earlier operand');
      return {[Symbol.toPrimitive]() { step('earlier coercion'); return 'prefix'; }};
    },
    finish(sent, saved) {
      assert.equal(this, probe);
      step('finish');
      return [sent, saved];
    },
  };
  Object.defineProperty(target, 'use', {configurable: true, get() {
    step('callee');
    if (fault === 'noncallable') return 7;
    return function (value, tail) {
      assert.equal(this, target);
      step('call');
      return [value, tail];
    };
  }});
  let item = retained ? function () { step('payload call'); return 17; } : 17;
  for (let depth = 2; depth >= 0; --depth) {
    const inner = item;
    item = depth === missingAt ? missing : {get value() { step(`get ${depth}`); return inner; }};
  }
  try {
    const result = run(target, probe, item);
    return {events, result: result === abrupt ? 'caught original' : result};
  } catch (error) {
    if (error !== abrupt && !(error instanceof TypeError)) throw error;
    return {events, error: error === abrupt ? 'original' : error.name};
  }
}

async function checkSelectionChain() {
  for (const [callee, label] of [['target.use', 'named'], ['target[probe.method()]', 'computed']]) {
    const code = `export function run(target, probe, item) {
      let first, second;
      return ${callee}(
        (second = ((first = (probe.same(item, null) || probe.same(item, (probe.discardTest1, undefined))
          ? (probe.discard1, undefined) : item[probe.first()])) === null ||
          probe.same(first, (probe.discardTest2, undefined))
            ? (probe.discard2, undefined) : first[probe.second()])) === null ||
          second === (probe.discardTest3, undefined)
            ? (probe.discard3, undefined) : second[probe.third()], null);
    }`;
    const source = join(root, `selection-chain-${label}.js`);
    writeFileSync(source, code);
    const {run: original} = await import('data:text/javascript,' + encodeURIComponent(code));
    for (const level of [0, 2]) {
      const output = join(root, `selection-chain-${label}-O${level}`);
      const abc = `${output}.abc`;
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js',
        '--target-api-version=18', `--opt-level=${level}`, `--output=${abc}`, source]);
      execFileSync(structure, [abc, output, '--value-source']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json')));
      const record = records.find(entry => entry.source_status !== 2);
      assert.ok(record?.source_complete, `${output} ${JSON.stringify(record?.source_failure)}`);
      const {run} = await import(pathToFileURL(join(output, record.source)));
      for (const missingAt of [0, 1, 2, -1]) for (const missing of [null, undefined]) {
        const expected = observeSelectionChain(original, missingAt, missing);
        for (const fault of [undefined, 'noncallable', ...new Set(expected.events)])
          assert.deepEqual(observeSelectionChain(run, missingAt, missing, fault),
            observeSelectionChain(original, missingAt, missing, fault),
            `${output} ${missingAt} ${missing} ${fault}`);
      }
    }
  }
}

async function checkSelectionCallObservations(form) {
  const concat = form === 'concat';
  const retained = form === 'retained' || form === 'retained-nested';
  const nested = form === 'retained-nested' || concat;
  for (const [callee, label] of [['target.use', 'named'], ['target[probe.method()]', 'computed']]) {
    const first = concat ? 'item === null' : 'probe.same(item, null)';
    const saved = `(snapshot = (${first} || !probe.same(item, probe.other, undefined)
      ? ${concat ? '(probe.discard1, undefined)' : 'undefined'} : item[probe.first()]))`;
    const test = nested ? `probe.same(${saved}, null)` : `${saved} === null`;
    const selection = `${test} || !probe.same(snapshot, probe.other, undefined)
        ? ${retained || concat ? '(probe.discard2, undefined)' : 'undefined'} : snapshot[probe.second()]`;
    let body = `return ${callee}(${selection});`;
    if (retained) body = `const sent = ${callee}(last = ((next = (${selection})) === null ||
      (probe.after, next === undefined) ? undefined : next[probe.third()]()), null);
      return probe.finish(sent, last);`;
    if (concat) body = `return ${callee}("first:" + probe.leading() + ", tail:" + (${selection}) + ":end");`;
    const code = `export function run(target, probe, item) {
      let snapshot, next, last;
      try { ${body} } catch (error) { return error; }
    }`;
    const name = `selection-call-observations-${label}-${form}`;
    const input = join(root, `${name}.js`);
    const output = join(root, name);
    const abc = `${output}.abc`;
    writeFileSync(input, code);
    const {run: original} = await import('data:text/javascript,' + encodeURIComponent(code));
    execFileSync(compiler, ['--module', '--merge-abc', '--extension=js',
      '--target-api-version=18', '--opt-level=2', `--output=${abc}`, input]);
    execFileSync(structure, [abc, output, '--debug-artifacts']);
    const {records} = JSON.parse(readFileSync(join(output, 'manifest.json')));
    const record = records.find(entry => entry.source_status !== 2);
    assert.ok(record?.source_complete, `${name} ${JSON.stringify(record?.source_failure)}`);
    const {run} = await import(pathToFileURL(join(output, record.source)));
    for (const missingAt of [0, 1, 2, -1]) for (const missing of [null, undefined]) {
      const expected = observeSelectionChain(original, missingAt, missing, undefined, retained);
      for (const fault of [undefined, 'noncallable', ...new Set(expected.events)])
        assert.deepEqual(observeSelectionChain(run, missingAt, missing, fault, retained),
          observeSelectionChain(original, missingAt, missing, fault, retained), `${name} ${missingAt} ${missing} ${fault}`);
    }
  }
}

function observeSavedPredicate(make, initial, replacement, fault) {
  const events = [];
  const abrupt = new Error('original');
  const step = event => {
    events.push(event);
    if (event === fault) throw abrupt;
  };
  let current = initial;
  const {run, set} = make(initial);
  const target = {};
  const probe = {
    name() { step('name'); return 'emit'; },
    key() { step('key'); return 'key'; },
    same(left, right) { assert.equal(this, probe); step('test'); return left === right; },
    get value() { step('read'); return current; },
    get missing() { step('missing'); },
    get mutate() {
      step('mutate');
      current = replacement;
      set(replacement);
      Object.defineProperty(target, 'emit', {value() { step('replacement'); }});
    },
  };
  Object.defineProperty(target, 'emit', {configurable: true, get() {
    step('callee');
    if (fault === 'noncallable') return 7;
    return function (value) {
      assert.equal(this, target);
      step('call');
      return value;
    };
  }});
  try { return {value: run(target, probe), events}; }
  catch (error) {
    if (error !== abrupt && !(error instanceof TypeError)) throw error;
    return {error: error === abrupt ? 'original' : error.name, events};
  }
}

async function checkSavedPredicateOperands() {
  for (const [read, sourceName] of [['current', 'capture'], ['probe.value', 'property']]) {
    for (const [callee, keyName] of [['target.emit', 'named'], ['target[probe.name()]', 'computed']]) {
      const name = `predicate-save-${sourceName}-${keyName}`;
      const code = `export function make(initial) {
        let current = initial;
        function run(target, probe) {
          let snapshot;
          return ${callee}(probe.same(${read}, null) ||
            (snapshot = ${read}, probe.mutate, snapshot === undefined)
              ? (probe.missing, undefined) : ${read}[probe.key()]);
        }
        return {run, set(value) { current = value; }};
      }`;
      const input = join(root, `${name}.js`);
      writeFileSync(input, code);
      const {make: original} = await import('data:text/javascript,' + encodeURIComponent(code));
      for (const level of [0, 2]) {
        const output = join(root, `${name}-O${level}`);
        const abc = `${output}.abc`;
        execFileSync(compiler, ['--module', '--merge-abc', '--extension=js',
          '--target-api-version=18', `--opt-level=${level}`, `--output=${abc}`, input]);
        execFileSync(structure, [abc, output, '--value-source']);
        const {records} = JSON.parse(readFileSync(join(output, 'manifest.json')));
        const record = records.find(entry => entry.source_status !== 2);
        assert.ok(record?.source_complete, `${output} ${JSON.stringify(record?.source_failure)}`);
        const {make} = await import(pathToFileURL(join(output, record.source)));
        for (const initial of [null, undefined, false, {key: 'before'}])
          for (const replacement of [null, undefined, {key: 'after'}])
            for (const fault of [undefined, 'name', 'callee', 'test', 'read', 'mutate', 'missing', 'key', 'noncallable', 'call'])
              assert.deepEqual(observeSavedPredicate(make, initial, replacement, fault),
                observeSavedPredicate(original, initial, replacement, fault), `${output} ${fault}`);
      }
    }
  }
}

async function checkSharedArmLiterals() {
  function trace(run, flags, fault) {
    const events = [], marker = new Error('original');
    const step = event => { events.push(event); if (event === fault) throw marker; };
    const out = {};
    Object.defineProperty(out, 'emit', {configurable: true, get() {
      step('outer lookup');
      return function (value) {
        step('outer call');
        return [this === out, value];
      };
    }});
    const input = {get key() { step('key'); return 'emit'; }};
    for (let i = 0; i < flags.length; ++i) Object.defineProperty(input, `test${i}`, {get() {
      step(`test ${i}`);
      Object.defineProperty(out, 'emit', {value() { throw new Error('member read again'); }});
      return flags[i];
    }});
    const builder = {get make() {
      step('inner lookup');
      return function (tag, value) {
        step(`inner call ${tag}`);
        return [this === builder, tag, Object.keys(value), value.id, Array.isArray(value.params), value.params.length];
      };
    }};
    try { return {events, result: run(out, input, builder)}; }
    catch (error) {
      if (error !== marker) throw error;
      return {events, threw: true};
    }
  }
  for (const [operator, count, callee] of [['&&', 2, 'out.emit'], ['||', 3, 'out[input.key]'], ['&&', 4, 'out.emit']]) {
    const predicate = Array.from({length: count}, (_, i) => `input.test${i} === true`).join(` ${operator} `);
    const code = `export function run(out, input, builder) {
      return ${callee}(${predicate}
        ? builder.make('yes', {id: 17, params: []})
        : builder.make('no', {id: 19, params: []}));
    }`;
    const {run: original} = await import('data:text/javascript,' + encodeURIComponent(code));
    for (const level of [0, 2]) {
      const output = join(root, `shared-arm-literal-${count}-O${level}`);
      const source = `${output}.js`, abc = `${output}.abc`;
      writeFileSync(source, code);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=18',
        `--opt-level=${level}`, `--output=${abc}`, source]);
      execFileSync(structure, [abc, output, '--value-source']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json')));
      const record = records.find(entry => entry.source_status !== 2);
      assert.ok(record?.source_complete, `${output} ${JSON.stringify(record?.source_failure)}`);
      const {run} = await import(pathToFileURL(join(output, record.source)));
      for (let mask = 0; mask < 1 << count; ++mask) {
        const flags = Array.from({length: count}, (_, i) => !!(mask & (1 << i)));
        const events = trace(original, flags).events;
        for (const fault of [undefined, ...events])
          assert.deepEqual(trace(run, flags, fault), trace(original, flags, fault), `${output} ${mask} ${fault}`);
      }
    }
  }
}

async function checkSharedArmReferences() {
  function trace(run, shape, flags, fault) {
    const events = [];
    const marker = new Error('original');
    const step = event => {
      events.push(event);
      if (event === fault) throw marker;
    };
    const out = {};
    const changed = () => { throw new Error('member looked up again'); };
    Object.defineProperty(out, 'emit', {configurable: true, get() {
      step('outer lookup');
      if (fault === 'noncallable') return 5;
      return function (value) {
        assert.equal(this, out);
        step('outer call');
        events.push(value);
      };
    }});
    const builder = {};
    Object.defineProperty(builder, 'join', {configurable: true, get() {
      step('inner lookup');
      return function (a, b) {
        assert.equal(this, builder);
        step('inner call');
        return [a, b];
      };
    }});
    let leftReads = 0;
    const object = (side, flag, label) => ({get item() {
      step(side + ' item');
      return {get ready() { step('ready'); return flag; }, get label() { step(side + ' label'); return label; }};
    }});
    const input = {
      get left() {
        step('left');
        Object.defineProperty(out, 'emit', {value: changed});
        if (++leftReads > 1) Object.defineProperty(builder, 'join', {value: changed});
        return shape === 'absent' ? null : object('left', flags[0], shape === 'falsy' ? 0 : 'L');
      },
      get right() {
        step('right');
        return shape === 'absent' ? undefined : object('right', false, shape === 'falsy' ? false : 'R');
      },
    };
    for (let i = 1; i < flags.length; ++i) Object.defineProperty(input, `flag${i}`, {get() {
      step(`flag ${i}`);
      return flags[i];
    }});
    try { return {events, result: run(out, input, builder)()}; }
    catch (error) {
      if (error === marker || error instanceof TypeError)
        return {events, error: error === marker ? 'original' : error.name};
      throw error;
    }
  }
  for (const [operator, count, fallback] of [['&&', 3, '||'], ['||', 4, '??']]) {
    const label = operator === '&&' ? 'and' : 'or';
    const tests = ['input.left?.item?.ready', ...Array.from({length: count - 1}, (_, i) => `input.flag${i + 1}`)];
    const selected = `builder.join(input.left?.item?.label ${fallback} "", input.right?.item?.label ${fallback} "")`;
    const literal = '{items:[]}';
    const arms = operator === '&&' ? `${literal} : ${selected}` : `${selected} : ${literal}`;
    const code = `export function run(out, input, builder) {
      return () => { out.emit(${tests.join(` ${operator} `)} ? ${arms}); };
    }`;
    const {run: original} = await import('data:text/javascript,' + encodeURIComponent(code));
    for (const api of [12, 18, 24]) for (const level of [0, 2]) {
      const output = join(root, `shared-arm-reference-${label}-${api}-O${level}`);
      const source = `${output}.js`, abc = `${output}.abc`;
      writeFileSync(source, code);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js',
        `--target-api-version=${api}`, `--opt-level=${level}`, `--output=${abc}`, source]);
      execFileSync(structure, [abc, output, '--value-source', '--workers', '8']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json')));
      const record = records.find(entry => entry.source_status !== 2);
      assert.ok(record?.source_complete, `${output} ${JSON.stringify(record?.source_failure)}`);
      const {run} = await import(pathToFileURL(join(output, record.source)));
      for (let mask = 0; mask < 1 << count; ++mask) {
        const flags = Array.from({length: count}, (_, i) => !!(mask & (1 << i)));
        for (const shape of ['present', 'absent', 'falsy']) {
          const events = trace(original, shape, flags).events;
          for (const fault of [undefined, 'noncallable', ...new Set(events.filter(event => typeof event === 'string'))])
            assert.deepEqual(trace(run, shape, flags, fault), trace(original, shape, flags, fault),
              `${output} ${mask} ${shape} ${fault}`);
        }
      }
    }
  }
}

async function checkIndexedArrayReferences() {
  const dependency = 'export let fmt; export function bind(value) { fmt = value; }';
  const dependencyName = 'array-formatter.mjs';
  const writeDependency = directory => {
    const file = join(directory, dependencyName);
    writeFileSync(file, dependency);
    return pathToFileURL(file);
  };
  const {bind: bindOriginal} = await import(writeDependency(root));
  function observe(run, bind, enabled, left, right, fault) {
    const events = [];
    const marker = new Error('array element');
    const step = event => { events.push(event); if (fault === event) throw marker; };
    const target = {};
    const formatter = {};
    Object.defineProperty(formatter, 'format', {configurable: true, get() {
      step('callee');
      if (fault === 'noncallable') return 0;
      return function (...args) {
        assert.equal(this, formatter);
        step('call');
        return args;
      };
    }});
    bind(formatter);
    const destination = new Proxy(target, {set(object, key, value) {
      step(`store ${key}`);
      return Reflect.set(object, key, value);
    }});
    const config = {
      get enabled() { step('enabled'); return enabled; },
      get left() {
        step('left');
        Object.defineProperty(formatter, 'format', {value() { step('replacement'); }});
        return left === null ? null : {get text() { step('text'); return left; }};
      },
      get right() {
        step('right');
        return right === undefined ? undefined : {get item() {
          step('item');
          return right === null ? null : {get code() { step('code'); return right; }};
        }};
      },
    };
    try { run(destination, config); return {events, target}; }
    catch (error) {
      if (error === marker || error instanceof TypeError)
        return {events, target, error: error === marker ? 'original' : error.name};
      throw error;
    }
  }
  const argument = 'fmt.format(config.left?.text ?? "", config.right?.item?.code ?? previous)';
  const cases = new Map([
    ['array', `[${argument}]`],
    ['nested-array', `{key: "index", rows: [${argument}]}`],
    ['object', `{key: "index", row: ${argument}}`],
    ['single-selection', '[fmt.format(config.left?.text ?? "", previous)]'],
  ]);
  let comparisons = 0;
  for (const [name, expression] of cases) {
    const input = join(root, `indexed-array-reference-${name}.mjs`);
    writeFileSync(input, `import {fmt} from './${dependencyName}';
export function run(dst, config) {
  const previous = 0;
  dst[previous] = 42;
  if (config.enabled) dst[1] = ${expression};
  return dst;
}`);
    const {run: original} = await import(pathToFileURL(input));
    for (const api of [12, 18, 24]) for (const level of [0, 2]) {
      const label = `${name}-${api}-O${level}`;
      const output = join(root, `indexed-array-reference-${label}`);
      const abc = `${output}.abc`;
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', `--target-api-version=${api}`,
        `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(structure, [abc, output, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json')));
      const record = records.find(entry => entry.source_status !== 2);
      assert.ok(record?.source_complete, `${label} ${JSON.stringify(record?.source_failure)}`);
      const emitted = join(output, record.source);
      const {bind} = await import(writeDependency(dirname(emitted)));
      const {run} = await import(pathToFileURL(emitted));
      for (const enabled of [false, true]) for (const left of [null, undefined, false, 'text'])
        for (const right of [null, undefined, 0, 'code']) {
          const reference = observe(original, bindOriginal, enabled, left, right);
          for (const fault of [undefined, 'noncallable', ...new Set(reference.events)]) {
            assert.deepEqual(observe(run, bind, enabled, left, right, fault),
              observe(original, bindOriginal, enabled, left, right, fault), `${label} ${enabled} ${left} ${right} ${fault}`);
            ++comparisons;
          }
        }
    }
  }
  console.log(`Indexed array Reference: ${comparisons} behavior comparisons passed`);
}

async function checkClosedArgumentOperands() {
  const dependencyName = 'closed-operand-format.mjs';
  const writeDependency = directory => {
    const path = join(directory, dependencyName);
    writeFileSync(path, 'export let format; export function bind(value) { format = value; }');
    return pathToFileURL(path);
  };
  const {bind: bindOriginal} = await import(writeDependency(root));
  function observe(run, bind, deferred, [enabled, limit, min, max, value], fault) {
    const events = [], output = [];
    const marker = new Error('closed operand');
    const step = event => { events.push(event); if (fault === event) throw marker; };
    const log = {};
    Object.defineProperty(log, 'emit', {configurable: true, get() {
      step('lookup');
      if (fault === 'noncallable') return 0;
      return function (payload) {
        assert.equal(this, log);
        step('emit');
        output.push(payload);
      };
    }});
    bind(function (locale, config, number) {
      assert.equal(this, undefined);
      assert.equal(locale, 'original');
      assert.deepEqual(config.params, []);
      step(`format ${config.id}`);
      return {[Symbol.toPrimitive]() { step(`convert ${config.id}`); return number; }};
    });
    const data = {get enabled() {
      step('enabled');
      Object.defineProperty(log, 'emit', {value() { step('replacement'); }});
      return enabled;
    }};
    for (const [name, datum] of Object.entries({limit, min, max, value, locale: 'original', prefix: 'prefix:'}))
      Object.defineProperty(data, name, {get() { step(name); return datum; }});
    try {
      const result = run(log, data, 4);
      if (deferred) result();
      return {events, output};
    } catch (error) {
      if (error === marker || error instanceof TypeError)
        return {events, output, error: error === marker ? 'original' : error.name};
      throw error;
    }
  }
  const code = (prefix, deferred) => {
    const item = (name, value) => `format(data.locale, {id: "${name}", params: []}, ${value})`;
    const min = item('min', 'data.min || index'), max = item('max', 'data.max && index');
    return `import {format} from './${dependencyName}';
export function run(log, data, index) {
  ${deferred ? 'return () => {' : ''} log.emit(data.enabled && index > data.limit
    ? data.min !== data.max ? ${prefix} + ${min} + "-" + ${max} + "" : "" + ${item('value', 'data.value || index')} + ""
    : "" + ${max} + ""); ${deferred ? '};' : ''}
}`;
  };
  const decompile = (source, label, api, level) => {
    const output = join(root, label), abc = `${output}.abc`;
    execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', `--target-api-version=${api}`,
      `--opt-level=${level}`, `--output=${abc}`, source]);
    execFileSync(structure, [abc, output, '--workers', '8', '--debug-artifacts']);
    const {records} = JSON.parse(readFileSync(join(output, 'manifest.json')));
    return {output, record: records.find(entry => entry.source_status !== 2)};
  };
  let comparisons = 0;
  const variants = [
    {name: 'direct', prefix: '""', deferred: false},
    {name: 'deferred', prefix: '"start:"', deferred: true},
    {name: 'getter', prefix: 'data.prefix', deferred: false, apis: [18], levels: [2]},
  ];
  for (const {name, prefix, deferred, apis = [12, 18, 24], levels = [2, 0]} of variants) {
    const source = join(root, `closed-argument-${name}.mjs`);
    writeFileSync(source, code(prefix, deferred));
    const {run: original} = await import(pathToFileURL(source));
    for (const api of apis) for (const level of levels) {
      const label = `closed-argument-${name}-${api}-O${level}`;
      const {output, record} = decompile(source, label, api, level);
      assert.ok(record?.source_complete, `${label} ${JSON.stringify(record?.source_failure)}`);
      const emitted = join(output, record.source);
      const {bind} = await import(writeDependency(dirname(emitted)));
      const {run} = await import(pathToFileURL(emitted));
      for (const facts of [[false, 0, 1, 3, 5], [true, 7, 1, 3, 5],
        [true, 0, 0, 3, 5], [true, 0, 3, 0, 5], [true, 0, 1, 1, 0]]) {
        const expected = observe(original, bindOriginal, deferred, facts);
        for (const fault of [undefined, 'noncallable', ...new Set(expected.events)]) {
          assert.deepEqual(observe(run, bind, deferred, facts, fault),
            observe(original, bindOriginal, deferred, facts, fault), `${label}/${facts}/${fault}`);
          ++comparisons;
        }
      }
    }
  }
  console.log(`Closed argument operands: ${comparisons} behavior comparisons passed`);
}

function observePostfixArgument(run, setup, counter, threshold, fault) {
  const events = [];
  const marker = new Error('numeric reference');
  const step = event => { events.push(event); if (fault === event) throw marker; };
  const target = {
    key() { step('key'); return 'emit'; },
    get threshold() { step('threshold'); return threshold; },
    get branch() { step('branch'); return 37; },
    get middle() { step('middle'); return 63; },
  };
  Object.defineProperty(target, 'emit', {configurable: true, get() {
    step('callee');
    if (fault === 'not callable') return 42;
    return function (...args) {
      assert.equal(this, target);
      step('call');
      return args;
    };
  }});
  const initial = {[Symbol.toPrimitive]() {
    step('coerce');
    Object.defineProperty(target, 'emit', {value() { step('replacement'); }});
    return counter;
  }};
  const factor = typeof counter === 'bigint' ? 2n : 2;
  try {
    const result = setup ? run(target, initial, factor, factor)() : run(target, initial, factor, factor);
    return {events, result};
  } catch (error) {
    if (error !== marker && !(error instanceof TypeError)) throw error;
    return {events, error: error === marker ? 'marker' : error.name};
  }
}

async function checkPostfixReferenceArguments() {
  const select = 'target.threshold > counter * scale ? target.branch : counter * fallback';
  const variants = [
    {name: 'named', expression: `target.emit(counter++ * scale, ${select})`},
    {name: 'computed', expression: `target[target.key()](counter++ * scale, ${select})`},
    {name: 'decrement', expression: `target.emit(counter-- * scale, ${select})`},
    {name: 'captured', expression: `target.emit(counter++ * scale, ${select})`, setup: true},
    {name: 'captured-computed', expression: `target[target.key()](counter-- * scale, ${select})`, setup: true},
    {name: 'later-observation', expression: `target.emit(counter++ * scale, ${select}, counter)`},
    {name: 'earlier-selection', expression: `target.emit(${select}, counter++ * scale, counter)`},
    {name: 'observable-argument', expression: `target.emit(counter++ * scale, target.middle, ${select})`},
    {name: 'prior-update', expression: `target.emit(previous * scale, ${select})`, prefix: 'const previous = counter++;'},
    {name: 'without-update', expression: `target.emit(counter * scale, ${select})`},
  ];
  for (const {name, expression, setup, prefix = ''} of variants) {
    const args = setup ? 'target, initial, scale, fallback' : 'target, counter, scale, fallback';
    const code = `export function run(${args}) { ${setup ? 'let counter = initial; return function () {' : ''}
      ${prefix} return ${expression}; ${setup ? '};' : ''} }\n`;
    const source = join(root, `postfix-reference-${name}.js`);
    writeFileSync(source, code);
    const {run: original} = await import('data:text/javascript,' + encodeURIComponent(code));
    for (const api of [18, 24]) for (const level of [0, 2]) {
      const output = join(root, `postfix-reference-${name}-${api}-O${level}`);
      const abc = `${output}.abc`;
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', `--target-api-version=${api}`,
        `--opt-level=${level}`, `--output=${abc}`, source]);
      execFileSync(structure, [abc, output, '--debug-artifacts', '--workers', '8']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json')));
      const record = records.find(entry => entry.source_status !== 2);
      assert.ok(record?.source_complete, `${output} ${JSON.stringify(record?.source_failure)}`);
      const {run} = await import(pathToFileURL(join(output, record.source)));
      for (const counter of [0, 4, NaN, 0n, 4n, '3']) for (const threshold of [0, 100]) {
        const expected = observePostfixArgument(original, setup, counter, threshold);
        for (const fault of [undefined, 'not callable', ...new Set(expected.events)])
          assert.deepEqual(observePostfixArgument(run, setup, counter, threshold, fault),
            observePostfixArgument(original, setup, counter, threshold, fault),
            `${output} ${counter} ${threshold} ${fault}`);
      }
    }
  }
}

function observeFieldArm(run, gates, fault, deferred) {
  const events = [];
  const marker = Error('field arm');
  const step = event => {
    events.push(event);
    if (event === fault) throw marker;
  };
  const receiver = {
    get key() { step('method key'); return 'emit'; },
    get emit() {
      step('callee');
      if (fault === 'not callable') return null;
      return function (value) {
        assert.equal(this, receiver);
        step('invoke');
        return value;
      };
    },
  };
  let field = 0;
  const state = {
    get ready() { step('test'); return gates[field++]; },
    get style() { step('style'); return {get size() { step('size'); return field + 10; }}; },
    get fallback() {
      step('fallback');
      Object.defineProperty(receiver, 'emit', {value() { step('replacement'); }});
      return field % 2;
    },
  };
  try {
    const value = run(receiver, state);
    return {events, result: deferred ? value() : value};
  } catch (error) {
    if (error !== marker && !(error instanceof TypeError)) throw error;
    return {events, error: error === marker ? 'marker' : error.name};
  }
}

async function checkFieldArmsWithDiscardedEffects() {
  const select = 'state.ready ? state.style.size : state.fallback ? 0 : 0';
  const fields = `{left: ${select}, right: ${select}}`;
  const variants = [
    {name: 'single', body: `return receiver.emit({left: ${select}});`},
    {name: 'two', body: `return receiver.emit(${fields});`},
    {name: 'comma', body: `return receiver.emit(${fields.replaceAll('state.fallback ? 0 : 0', '(state.fallback, 0)')});`},
    {name: 'captured', body: `return () => receiver.emit(${fields});`, deferred: true},
    {name: 'computed-reference', body: `return receiver[receiver.key](${fields});`},
    {name: 'before-reference', body: `const fields = ${fields}; return receiver.emit(fields);`},
    {name: 'pure-fallback', body: `return receiver.emit(${fields.replaceAll('state.fallback ? 0 : 0', '0')});`},
  ];
  let comparisons = 0;
  for (const {name, body, deferred} of variants) {
    const code = `export function run(receiver, state) { ${body} }`;
    const {run: original} = await import('data:text/javascript,' + encodeURIComponent(code));
    const input = join(root, `discarded-field-${name}.js`);
    writeFileSync(input, code);
    for (const api of [12, 24]) for (const level of [0, 2]) {
      const output = join(root, `discarded-field-${name}-${api}-O${level}`);
      const abc = `${output}.abc`;
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', `--target-api-version=${api}`,
        `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(structure, [abc, output, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json')));
      const record = records.find(entry => entry.source_status !== 2);
      assert.ok(record?.source_complete, `${output} ${JSON.stringify(record?.source_failure)}`);
      const {run} = await import(pathToFileURL(join(output, record.source)));
      for (const gates of [[false, false], [false, true], [true, false], [true, true]]) {
        const expected = observeFieldArm(original, gates, undefined, deferred);
        for (const fault of [undefined, 'not callable', ...new Set(expected.events)]) {
          assert.deepEqual(observeFieldArm(run, gates, fault, deferred),
            observeFieldArm(original, gates, fault, deferred), `${output} ${gates} ${fault}`);
          comparisons++;
        }
      }
    }
  }
  console.log(`${comparisons} object-field arm comparisons preserve the callee, branch effects and exceptions`);
}

async function observeEarlierArgument(run, ready, mode, fault) {
  const events = [];
  const marker = Error('argument');
  const step = event => {
    events.push(event);
    if (event === fault) throw marker;
  };
  const receiver = {get emit() {
    step('callee');
    if (fault === 'noncallable') return 0;
    return function (...args) {
      assert.equal(this, receiver);
      step('invoke');
      return args;
    };
  }};
  const input = {
    get key() { step('key'); return 'emit'; },
    get before() { step('before'); return mode; },
    get group() {
      step('group');
      Object.defineProperty(receiver, 'emit', {value() { step('replacement'); }});
      return {get phone() {
        step('phone');
        return mode;
      }};
    },
    get earlier() { step('earlier'); return 3; },
    get other() { step('other'); return 4; },
    get ready() { step('test'); return ready; },
    get first() { step('first arm'); return 5; },
    get second() { step('second arm'); return 6; },
    get tail() { step('tail'); return 'end'; },
    report(error) {
      assert.ok(error === marker || error instanceof TypeError);
      step('catch');
      return error === marker ? 'caught marker' : error.name;
    },
  };
  try { return {events, result: await run(receiver, input, mode)}; }
  catch (error) {
    assert.ok(error === marker || error instanceof TypeError);
    return {events, error: error === marker ? 'marker' : error.name};
  }
}

async function checkEarlierEagerArguments() {
  const compare = 'mode === input.group.phone';
  const select = 'input.ready ? "" : mode';
  const args = `${compare}, ${select}, input.tail`;
  const variants = [
    ['async-equality', 'async ', `receiver.emit(${args})`],
    ['protected-equality', '', `receiver.emit(${args})`, true],
    ['computed', 'async ', `receiver[input.key](${args})`],
    ['two-reads', '', `receiver.emit(input.before === input.group.phone, ${select}, input.tail)`, true],
    ['arithmetic-chain', 'async ', `receiver.emit((input.group.phone + 2) * 3, ${select}, input.tail)`],
    ['two-earlier', 'async ', `receiver.emit(input.before === input.group.phone, input.earlier === input.other, ${select}, input.tail)`],
    ['effectful-arms', 'async ', `receiver.emit(${compare}, input.ready ? input.first : input.second, input.tail)`],
    ['later-equality', 'async ', `receiver.emit(${select}, ${compare}, input.tail)`],
    ['normal', '', `receiver.emit(${args})`],
  ];
  let comparisons = 0;
  for (const [name, prefix, expression, caught] of variants) {
    const body = `return ${expression};`;
    const code = `export ${prefix}function run(receiver, input, mode) {
      ${caught ? `try { ${body} } catch (error) { return input.report(error); }` : body}
    }`;
    const {run: original} = await import('data:text/javascript,' + encodeURIComponent(code));
    const input = join(root, `earlier-eager-${name}.js`);
    writeFileSync(input, code);
    for (const api of [12, 24]) for (const level of [0, 2]) {
      const output = join(root, `earlier-eager-${name}-${api}-O${level}`);
      const abc = `${output}.abc`;
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', `--target-api-version=${api}`,
        `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(structure, [abc, output, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json')));
      const record = records.find(entry => entry.source_status !== 2);
      assert.ok(record?.source_complete, `${output} ${JSON.stringify(record?.source_failure)}`);
      const {run} = await import(pathToFileURL(join(output, record.source)));
      for (const ready of [false, true]) for (const mode of [1, 'phone']) {
        const {events} = await observeEarlierArgument(original, ready, mode);
        for (const fault of [undefined, 'noncallable', ...new Set(events)]) {
          assert.deepEqual(await observeEarlierArgument(run, ready, mode, fault),
            await observeEarlierArgument(original, ready, mode, fault), `${output} ${mode} ${ready} ${fault}`);
          comparisons++;
        }
      }
    }
  }
  const before = (receiver, input, mode) => receiver.emit(mode === input.group.phone, input.ready ? '' : mode, input.tail);
  const reordered = (receiver, input, mode) => {
    const selected = input.ready ? '' : mode;
    return receiver.emit(mode === input.group.phone, selected, input.tail);
  };
  assert.notDeepEqual(await observeEarlierArgument(before, true, 1), await observeEarlierArgument(reordered, true, 1));
  console.log(`${comparisons} earlier argument comparisons preserve the original member, operand order and catch`);
}

async function observeGuardedArgument(build, kind, result, fault) {
  const events = [];
  const marker = Error('guarded argument');
  const task = {};
  const step = event => {
    events.push(event);
    if (event === fault) throw marker;
  };
  const pool = {get execute() {
    step('outer lookup');
    return function (given, value) {
      assert.equal(this, pool);
      assert.equal(given, task);
      step('outer call');
      return fault === 'rejection' ? Promise.reject(marker) : Promise.resolve(value);
    };
  }};
  const item = {get toDataBean() {
    step('inner lookup');
    Object.defineProperty(pool, 'execute', {value() { step('outer replacement'); }});
    if (kind === 'missing') return undefined;
    if (kind === 'null') return null;
    if (kind === 'noncallable') return 7;
    Object.defineProperty(item, 'toDataBean', {value() { step('inner replacement'); }});
    return function (...args) {
      assert.equal(this, item);
      step(args.length ? `inner call ${args[0]}` : 'inner call');
      return result;
    };
  }};
  const input = {
    get key() { step('outer key'); return 'execute'; },
    get innerKey() { step('inner key'); return 'toDataBean'; },
    get arg() { step('inner argument'); return 'operand'; },
    get fallback() { step('fallback'); return 'fallback'; },
    get hint() { step('hint'); return false; },
    report(error) {
      assert.ok(error === marker || error instanceof TypeError);
      step('catch');
      return error === marker ? 'caught marker' : error.name;
    },
  };
  try {
    const value = await build(task)(pool, item, input);
    return {events, result: value === item ? 'original item' : value};
  } catch (error) {
    assert.ok(error === marker || error instanceof TypeError);
    return {events, error: error === marker ? 'marker' : error.name};
  }
}

async function checkGuardedCallsInSelectedArguments() {
  const variants = [
    ['or', 'return await pool.execute(task, item.toDataBean?.() || item);'],
    ['nullish', 'return await pool.execute(task, item.toDataBean?.() ?? item);'],
    ['computed', 'return await pool[input.key](task, item[input.innerKey]?.() || item);'],
    ['inner-argument', 'return await pool.execute(task, item.toDataBean?.(input.arg) || input.fallback);'],
    ['protected', `try { return await pool.execute(task, item.toDataBean?.() || item); }
      catch (error) { return input.report(error); }`],
    ['three-way', 'return await pool.execute(task, item.toDataBean?.() || input.hint || item);'],
    ['saved', 'const saved = item.toDataBean?.(); return await pool.execute(task, saved || item);', [0, 2]],
    ['unconditional', 'return await pool.execute(task, item.toDataBean() || item);', [0, 2]],
    ['no-fallback', 'return await pool.execute(task, item.toDataBean?.());', [0, 2]],
  ];
  let comparisons = 0;
  for (const [name, body, levels = [2]] of variants) {
    const code = `export function build(task) { return async function (pool, item, input) { ${body} }; }`;
    const {build: original} = await import('data:text/javascript,' + encodeURIComponent(code));
    const input = join(root, `guarded-argument-${name}.js`);
    writeFileSync(input, code);
    for (const api of [12, 24]) for (const level of levels) {
      const output = join(root, `guarded-argument-${name}-${api}-O${level}`);
      const abc = `${output}.abc`;
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', `--target-api-version=${api}`,
        `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(structure, [abc, output, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json')));
      const record = records.find(entry => entry.source_status !== 2);
      assert.ok(record?.source_complete, `${output} ${JSON.stringify(record?.source_failure)}`);
      const {build} = await import(pathToFileURL(join(output, record.source)));
      for (const kind of ['method', 'missing', 'null', 'noncallable']) {
        for (const value of kind === 'method' ? [undefined, null, false, 0, '', 'bean'] : [undefined]) {
          const {events} = await observeGuardedArgument(original, kind, value);
          for (const fault of [undefined, 'rejection', ...new Set(events)]) {
            assert.deepEqual(await observeGuardedArgument(build, kind, value, fault),
              await observeGuardedArgument(original, kind, value, fault), `${output} ${kind} ${String(value)} ${fault}`);
            comparisons++;
          }
        }
      }
    }
  }
  console.log(`${comparisons} guarded argument comparisons preserve both callees, short circuit and rejection`);
}

function observePhasedPostfix(run, numeric, gate, fallback, fault) {
  const events = [];
  const marker = Error('postfix argument');
  const step = event => { events.push(event); if (fault === event) throw marker; };
  const target = {get key() { step('key'); return 'emit'; }};
  Object.defineProperty(target, 'emit', {configurable: true, get() {
    step('callee');
    return function (...args) {
      assert.equal(this, target);
      step('invoke');
      return args;
    };
  }});
  const values = new Proxy({}, {get(_, key) { step(`index ${key}`); return key; }});
  const input = {
    get key() { step('select key'); return fallback ? undefined : 'key'; },
    get left() { step('left'); return 'left'; },
    get right() { step('right'); return 'right'; },
    get high() { step('high'); return 'high'; },
    get low() { step('low'); return 'low'; },
    preflight() { step('preflight'); },
    handle(error, savedCounter) {
      assert.ok(error === marker || error instanceof TypeError);
      step('catch');
      return [error === marker ? 'marker' : error.name, savedCounter === counter ? 'initial' : savedCounter];
    },
  };
  const counter = {[Symbol.toPrimitive]() {
    step('coercion');
    Object.defineProperty(target, 'emit', {value() { step('replacement'); }});
    return numeric;
  }};
  try { return {events, result: run(target, values, input, counter, gate, fallback)}; }
  catch (error) {
    assert.ok(error === marker || error instanceof TypeError);
    return {events, error: error === marker ? 'marker' : error.name};
  }
}

async function checkPhasedPostfixReferenceArguments() {
  const select = 'gate ? input.left : input.right';
  const variants = [
    {name: 'later-index', body: `return log.emit(${select}, values[counter++], counter);`},
    {name: 'computed-nullish', body: `return log[log.key](input.key ?? fallback, values[counter--], counter);`},
    {name: 'two-updates', body: `return log.emit(input.key || fallback, values[counter++], values[counter--], counter);`},
    {name: 'earlier-index', body: `return log.emit(values[counter++], ${select});`},
    {name: 'between-selections', body: `return log.emit(${select}, values[counter++], fallback ? input.high : input.low);`},
    {name: 'post-try', outside: true, body: `return log.emit(${select}, values[counter++], counter);`},
    {name: 'saved-before-reference', prefix: 'const previous = counter++;',
      body: `return log.emit(${select}, values[previous], counter);`, observeCounter: true},
    {name: 'different-catch-values', body: `return log.emit(${select}, values[counter++], input.high);`,
      observeCounter: true, reject: true},
  ];
  for (const {name, body, outside, prefix = '', observeCounter, reject} of variants) {
    const guarded = outside ? `try { input.preflight(); } catch (error) { input.handle(error); } ${body}` :
      `try { ${prefix} ${body} } catch (error) { return input.handle(error${observeCounter ? ', counter' : ''}); }`;
    const code = `export function run(log, values, input, counter, gate, fallback) { ${guarded} }`;
    const {run: original} = await import('data:text/javascript,' + encodeURIComponent(code));
    const source = join(root, `phased-postfix-${name}.js`);
    writeFileSync(source, code);
    for (const level of [0, 2]) {
      const output = `${source}-O${level}`;
      const abc = `${output}.abc`;
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=18',
        `--opt-level=${level}`, `--output=${abc}`, source]);
      execFileSync(structure, [abc, output, '--debug-artifacts', '--workers', '8']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json')));
      const record = records.find(entry => entry.source_status !== 2);
      if (reject) {
        assert.ok(!record?.source_complete, output);
        assert.equal(record?.source_failure?.call_reference?.route?.gate, 4 /* kSplitCatch */,
          `${output} ${JSON.stringify(record?.source_failure)}`);
        continue;
      }
      assert.ok(record?.source_complete, `${output} ${JSON.stringify(record?.source_failure)}`);
      const {run} = await import(pathToFileURL(join(output, record.source)));
      for (const numeric of [0, NaN, 4n, Symbol('non-numeric')]) for (const gate of [false, true])
        for (const fallback of [false, true]) {
          const {events} = observePhasedPostfix(original, numeric, gate, fallback);
          for (const fault of [undefined, ...new Set(events.filter(event => event !== 'catch'))])
            assert.deepEqual(observePhasedPostfix(run, numeric, gate, fallback, fault),
              observePhasedPostfix(original, numeric, gate, fallback, fault), `${output} ${gate} ${fallback} ${fault}`);
        }
    }
  }
}

const leftSelection = 'left.node?.group?.id';
const rightSelection = 'right.node?.id';
const predicate = `${leftSelection} === ${rightSelection}`;
const payload = `${predicate} ? left.yes : right.no`;
const sequentialSelections = [
  {name: 'scalar-condition', result: `target.emit(${payload})`},
  {name: 'object-condition', result: `target.emit({alignment: ${payload}})`},
  {name: 'array-condition', result: `target.emit([${payload}])`},
  {name: 'nested-object-condition', result: `target[target.key()]({first: left.leading,
      nested: {alignment: ${payload}}, tail: right.tail})`},
  {name: 'deferred-condition', result: `() => target.emit({alignment: ${payload}})`, deferred: true},
  {name: 'precomputed-left', prefix: `const first = ${leftSelection};`,
    result: `target.emit({alignment: first === ${rightSelection} ? left.yes : right.no})`},
  {name: 'without-outer-condition', result: `target.emit(${predicate})`},
];

function observeSequentialSelections(run, leftState, rightState, missing, fault, deferred) {
  const trace = [];
  const abrupt = Error('selected type');
  const step = event => { trace.push(event); if (fault === event) throw abrupt; };
  const target = {key() { step('key'); return 'emit'; }};
  const leftNode = {get group() {
    step('left group');
    if (leftState === 1) return missing;
    return {get id() { step('left id'); return leftState === 2 ? 0 : 1; }};
  }};
  const left = {
    get node() {
      step('left node');
      Object.defineProperty(target, 'emit', {value(value) {
        assert.equal(this, target);
        step('replacement');
        return value;
      }});
      return leftState === 0 ? missing : leftNode;
    },
    get leading() { step('first field'); return 42; },
    get yes() { step('yes'); return 'yes'; },
  };
  const right = {
    get node() {
      step('right node');
      return rightState === 0 ? missing : {get id() { step('right id'); return rightState === 1 ? 0 : 1; }};
    },
    get tail() { step('last field'); return 13; },
    get no() { step('no'); return 'no'; },
  };
  Object.defineProperty(target, 'emit', {configurable: true, get() {
    step('callee');
    if (fault === 'noncallable') return 7;
    return function (value) {
      assert.equal(this, target);
      step('call');
      return value;
    };
  }});
  try {
    const value = run(target, left, right);
    return {trace, result: deferred ? value() : value};
  } catch (error) {
    if (error !== abrupt && !(error instanceof TypeError)) throw error;
    return {trace, error: error === abrupt ? 'selected' : error.name};
  }
}

async function checkSequentialSelections() {
  for (const {name, result, prefix = '', deferred} of sequentialSelections) {
    const code = `export function run(target, left, right) { ${prefix} return ${result}; }\n`;
    const input = join(root, `sequential-selections-${name}.js`);
    writeFileSync(input, code);
    const {run: original} = await import('data:text/javascript,' + encodeURIComponent(code));
    for (const api of [18, 24]) for (const level of [0, 2]) {
      const output = join(root, `sequential-selections-${name}-${api}-O${level}`);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js',
        `--target-api-version=${api}`, `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(structure, [abc, output, '--debug-artifacts', '--workers', '8']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json')));
      const record = records.find(row => row.source_status !== 2);
      assert.ok(record?.source_complete, `${output} ${JSON.stringify(record?.source_failure)}`);
      const {run} = await import(pathToFileURL(join(output, record.source)));
      for (const l of [0, 1, 2, 3]) for (const r of [0, 1, 2]) for (const missing of [null, undefined]) {
        const expected = observeSequentialSelections(original, l, r, missing, undefined, deferred);
        for (const fault of [undefined, 'noncallable', ...new Set(expected.trace)])
          assert.deepEqual(observeSequentialSelections(run, l, r, missing, fault, deferred),
            observeSequentialSelections(original, l, r, missing, fault, deferred),
            `${output}/${l}/${r}/${missing}/${fault}`);
      }
    }
  }
}

async function checkNestedShortCircuitDecision() {
  const argument = `(gate.ready && (config.read().lookup("a") !== undefined ||
    config.read().lookup("b") !== undefined || config.read().lookup("c") === undefined)
      ? config.read() + "yes" + "end" : config.read())`;
  const observe = (run, ready, values, fault) => {
    const events = [];
    const marker = new Error(fault);
    const at = (event, value) => {
      events.push(event);
      if (fault === event) throw marker;
      return value;
    };
    const gate = {get ready() { return at('gate', ready); }};
    const output = {get finish() {
      return at('callee', fault === 'noncallable' ? 5 : function (original, selected) {
        assert.equal(this, output);
        assert.equal(original, config);
        return at('call', selected === reader ? 'reader' : selected);
      });
    }};
    const reader = {
      lookup(key) { assert.equal(this, reader); return at(key, values['abc'.indexOf(key)]); },
      [Symbol.toPrimitive]() { return at('coerce', 'selected'); },
    };
    let reads = 0;
    const config = {read() {
      assert.equal(this, config);
      if (fault === 'replace') Object.defineProperty(output, 'finish', {value() { return at('replacement'); }});
      return at(`read ${++reads}`, reader);
    }};
    try { return {value: run(output, gate, config), events}; }
    catch (error) { return {error: error === marker ? 'original' : error.name, events}; }
  };
  let comparisons = 0;
  for (const [name, suffix] of [['direct', ''], ['comparison', ' === 0']]) for (const level of [0, 2]) {
    const label = `nested-short-circuit-decision-${name}-O${level}`;
    const output = join(root, label);
    const source = `export function run(output, gate, config) { return output.finish(config, ${argument}${suffix}); }`;
    const input = `${output}.js`, abc = `${output}.abc`;
    writeFileSync(input, source);
    const {run: original} = await import('data:text/javascript,' + encodeURIComponent(source));
    execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=18',
      `--opt-level=${level}`, `--output=${abc}`, input]);
    execFileSync(structure, [abc, output, '--workers', '8', '--debug-artifacts']);
    const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
    const record = records.find(entry => entry.source_status !== 2);
    assert.ok(record?.source_complete, `${label} ${JSON.stringify(record?.source_failure)}`);
    const {run} = await import(pathToFileURL(join(output, record.source)));
    for (const ready of [false, true]) for (const values of [[1, 0, 0], [undefined, 0, undefined],
      [undefined, undefined, 0], [undefined, undefined, undefined]]) {
      for (const fault of [undefined, 'callee', 'noncallable', 'gate', 'read 1', 'read 2', 'read 3',
        'read 4', 'a', 'b', 'c', 'coerce', 'call', 'replace']) {
        assert.deepEqual(observe(run, ready, values, fault), observe(original, ready, values, fault),
          `${label}/${ready}/${values}/${fault}`);
        comparisons++;
      }
    }
  }
  console.log(`Nested short-circuit decision: ${comparisons} behavior comparisons passed`);
}

async function checkLateSealedArguments() {
  const named = 'probe.factory().record';
  const computed = 'probe.factory()[probe.key()]';
  const options = '{from: input?.from, kind}';
  const protect = expression => `try { ${expression}; } catch (error) { return probe.catchCall(error); }`;
  const cases = [
    ['return', protect(`return ${named}(value.id, 1, input?.time, ${options})`)],
    ['statement', `${protect(`${named}(value.id, 1, input?.time, ${options})`)} return 99;`],
    ['computed', protect(`return ${computed}(value.id, value.token, input?.time, ${options})`)],
    ['distinct-reads', protect(`return ${named}(value.id, 1, input?.time, {from: input?.from, other: value.id})`)],
    ['shared-read', protect(`const id = value.id; return ${named}(id, 1, input?.time, {from: input?.from, other: id})`)],
    ['different-catch', `let id; try { id = value.id; } catch (error) { return probe.catchId(error); }
      ${protect(`return ${named}(id, 1, input?.time, ${options})`)}`],
  ];
  const observe = (run, present, fault) => {
    const events = [];
    const marker = new Error('original');
    const step = (event, result) => {
      events.push(event);
      if (event === fault) throw marker;
      return result;
    };
    const call = function (...args) {
      assert.equal(this, receiver);
      return step('call', args);
    };
    const receiver = {get record() { return step('callee', fault === 'noncallable' ? 5 : call); }};
    const probe = {
      factory() { return step('receiver', receiver); },
      key() { return step('key', 'record'); },
      catchId(error) { return step('catch id', error === marker ? 'original' : error.name); },
      catchCall(error) { return step('catch call', error === marker ? 'original' : error.name); },
    };
    let reads = 0;
    const value = {
      get id() {
        if (fault === 'replace') Object.defineProperty(receiver, 'record', {
          value() { return step('replacement', 701); },
        });
        return step(`id ${++reads}`, reads);
      },
      get token() { return step('token', 17); },
    };
    const input = present ? {
      get time() { return step('time', 31); },
      get from() { return step('from', 'origin'); },
    } : null;
    return {result: run(probe, value, input, 57), events};
  };
  let comparisons = 0;
  for (const [name, body] of cases) for (const level of [0, 2]) {
    const label = `late-sealed-argument-${name}-O${level}`;
    const output = join(root, label);
    const code = `export function run(probe, value, input, kind) { ${body} }`;
    const input = `${output}.js`, abc = `${output}.abc`;
    writeFileSync(input, code);
    const {run: original} = await import('data:text/javascript,' + encodeURIComponent(code));
    execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=18',
      `--opt-level=${level}`, `--output=${abc}`, input]);
    execFileSync(structure, [abc, output, '--workers', '8', '--debug-artifacts']);
    const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
    const record = records.find(entry => entry.source_status !== 2);
    assert.ok(record?.source_complete, `${label} ${JSON.stringify(record?.source_failure)}`);
    const {run} = await import(pathToFileURL(join(output, record.source)));
    for (const present of [false, true]) {
      const {events} = observe(original, present);
      for (const fault of [undefined, 'noncallable', 'replace', ...events]) {
        assert.deepEqual(observe(run, present, fault), observe(original, present, fault),
          `${label}/${present}/${fault}`);
        comparisons++;
      }
    }
  }
  console.log(`Late sealed call arguments: ${comparisons} behavior comparisons passed`);
}

async function checkEnclosingJoinArguments() {
  const height = `self.isPC ? 1 : self.isChatbotConversation && self.isDeviceHasSim &&
    self.isOpenRCS && self.hasChatbotFloatMenusDisplay() || self.isPubPort &&
    self.showSmartMmsMenuStatus !== status.SHOW_MENU && !self.isInSelectMode ? 0 : self.lastListHeight`;
  const keys = ['isPC', 'isChatbotConversation', 'isDeviceHasSim', 'isOpenRCS',
    'hasChatbotFloatMenusDisplay', 'isPubPort', 'showSmartMmsMenuStatus', 'isInSelectMode'];
  function trace(run, flags, fault) {
    const events = [];
    const marker = {};
    const step = (name, value) => {
      events.push(name);
      if (fault === name) throw marker;
      return value;
    };
    const row = {
      create() { assert.equal(this, row); step('create'); },
      width(value) { assert.equal(this, row); assert.equal(value, '100%'); step('width'); },
      get height() {
        return step('height lookup', function (value) {
          assert.equal(this, row);
          step('height call');
          events.push(value);
        });
      },
      visibility(value) { assert.equal(value, 0); step('visibility'); },
    };
    const state = {
      get lastListHeight() { return step('lastListHeight', 517); },
      hasChatbotFloatMenusDisplay() {
        assert.equal(this, state);
        return step('hasChatbotFloatMenusDisplay', flags[4]);
      },
    };
    keys.forEach((key, i) => {
      if (i === 4) return;
      Object.defineProperty(state, key, {get() {
        if (i === 0) Object.defineProperty(row, 'height', {value(value) {
          assert.equal(this, row);
          step('replacement');
          events.push(value);
        }});
        return step(key, flags[i]);
      }});
    });
    const status = {get SHOW_MENU() { return step('SHOW_MENU', false); }};
    try { run(row, state, status); return {events}; }
    catch (error) { assert.equal(error, marker); return {events, threw: true}; }
  }
  let comparisons = 0;
  for (const [name, statement] of [
    ['enclosing-join', `Row.height(${height});`],
    ['saved-before-reference', `const height = ${height}; Row.height(height);`],
  ]) {
    const code = `export function run(Row, self, status) {
      Row.create(); Row.width('100%'); ${statement} Row.visibility(0);
    }`;
    const {run: original} = await import('data:text/javascript,' + encodeURIComponent(code));
    for (const level of [0, 2]) {
      const output = join(root, `${name}-O${level}`);
      const source = `${output}.js`, abc = `${output}.abc`;
      writeFileSync(source, code);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=14',
        `--opt-level=${level}`, `--record-name=${name}`, `--source-file=${name}.js`, `--output=${abc}`, source]);
      execFileSync(structure, [abc, output, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json')));
      const record = records.find(entry => entry.source_status !== 2);
      assert.ok(record?.source_complete, `${name}/O${level} ${JSON.stringify(record?.source_failure)}`);
      const {run} = await import(pathToFileURL(join(output, record.source)));
      for (let mask = 0; mask < 1 << keys.length; ++mask) {
        const flags = keys.map((_, i) => Boolean(mask & (1 << i)));
        const {events} = trace(original, flags);
        assert.ok(events.includes(name === 'enclosing-join' ? 'height call' : 'replacement'));
        for (const fault of [undefined, ...events.filter(event => typeof event === 'string')]) {
          assert.deepEqual(trace(run, flags, fault), trace(original, flags, fault), `${name}/O${level}/${mask}/${fault}`);
          ++comparisons;
        }
      }
    }
  }
  console.log(`Enclosing join arguments: ${comparisons} behavior comparisons passed`);
}

async function checkOptionalLiteralArguments() {
  const options = `{
    textContent: text,
    fontSize: {id: -1, type: 10002, params: ['body'], bundleName: 'example', moduleName: 'entry'},
    fontWeight: 500, wordBreak: WordBreak.BREAK_ALL, fontFamily: 'Sans', maxLines: 1
  }`;
  const operand = `Number((owner.getUIContext() ?? fallback.getUIContext())
    ?.getMeasureUtils()?.measureTextSize(${options})?.width)`;
  const variants = [
    ['nested', `return owner.getUIContext().px2vp(${operand});`],
    ['single', 'return owner.getUIContext().px2vp(Number(fallback?.measureTextSize({textContent: text})?.width));'],
    ['earlier-argument', `const receiver = owner.getUIContext(); const value = ${operand}; return receiver.px2vp(value);`],
  ];
  function trace(run, mode, fault) {
    const events = [];
    const marker = {};
    const number = Object.getOwnPropertyDescriptor(globalThis, 'Number');
    const wordBreak = Object.getOwnPropertyDescriptor(globalThis, 'WordBreak');
    const hit = (name, value) => {
      events.push(name);
      if (fault === name) throw marker;
      return value;
    };
    const replace = () => {
      Object.defineProperty(sink, 'px2vp', {configurable: true, value(value) {
        assert.equal(this, sink);
        return hit('replacement px2vp', value);
      }});
      Object.defineProperty(globalThis, 'Number', {configurable: true, value(value) {
        return hit('replacement Number', value);
      }});
    };
    const sink = {get px2vp() {
      return hit('px2vp lookup', function (value) {
        assert.equal(this, sink);
        return hit('px2vp call', value);
      });
    }};
    const measure = {get measureTextSize() {
      replace();
      return hit('measure lookup', function (input) {
        assert.equal(this, measure);
        assert.equal(input.textContent, 'text');
        if (input.fontSize) assert.deepEqual(input.fontSize.params, ['body']);
        return hit('measure call', mode === 'no-result' ? undefined : {get width() {
          return hit('width', mode === 'zero' ? 0 : '17');
        }});
      });
    }};
    const context = {getMeasureUtils() {
      assert.equal(this, context);
      return hit('measure utils', mode === 'no-utils' ? null : measure);
    }};
    measure.getUIContext = function () {
      assert.equal(this, measure);
      return hit('fallback context', mode === 'no-context' ? undefined : context);
    };
    let contexts = 0;
    const owner = {getUIContext() {
      assert.equal(this, owner);
      if (++contexts === 1) return hit('receiver context', sink);
      replace();
      return hit('argument context', mode === 'fallback' ? null : mode === 'no-context' ? undefined : context);
    }};
    Object.defineProperty(globalThis, 'Number', {configurable: true, get() {
      return hit('Number lookup', function (value) {
        assert.equal(this, undefined);
        return hit('Number call', number.value(value));
      });
    }});
    Object.defineProperty(globalThis, 'WordBreak', {configurable: true, value: {get BREAK_ALL() {
      return hit('wordBreak', 3);
    }}});
    try { return {events, value: run(owner, measure, 'text')}; }
    catch (error) { assert.equal(error, marker); return {events, threw: true}; }
    finally {
      Object.defineProperty(globalThis, 'Number', number);
      if (wordBreak) Object.defineProperty(globalThis, 'WordBreak', wordBreak);
      else delete globalThis.WordBreak;
    }
  }
  let comparisons = 0;
  for (const [name, body] of variants) {
    const code = `export function run(owner, fallback, text) { ${body} }`;
    const {run: original} = await import('data:text/javascript,' + encodeURIComponent(code));
    for (const level of [0, 2]) {
      const output = join(root, `optional-literal-${name}-O${level}`);
      const source = `${output}.js`, abc = `${output}.abc`;
      writeFileSync(source, code);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=14',
        `--opt-level=${level}`, `--record-name=${name}`, `--source-file=${name}.js`, `--output=${abc}`, source]);
      execFileSync(structure, [abc, output, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json')));
      const record = records.find(entry => entry.source_status !== 2);
      assert.ok(record?.source_complete, `${output} ${JSON.stringify(record?.source_failure)}`);
      const {run} = await import(pathToFileURL(join(output, record.source)));
      for (const mode of ['present', 'zero', 'fallback', 'no-context', 'no-utils', 'no-result']) {
        const {events} = trace(original, mode);
        for (const fault of [undefined, ...new Set(events)]) {
          assert.deepEqual(trace(run, mode, fault), trace(original, mode, fault), `${name}/O${level}/${mode}/${fault}`);
          ++comparisons;
        }
      }
    }
  }
  console.log(`Optional literal arguments: ${comparisons} behavior comparisons passed`);
}

async function checkGroupedOptionalArguments() {
  const grouped = '((input.a?.b)?.c)?.d || (input.a?.b)?.e || null';
  const variants = [
    ['named', `try { return receiver.method(${grouped}); } catch (error) { return error; }`],
    ['computed', `try { return receiver[input.key](${grouped}); } catch (error) { return error; }`],
    ['later-catch', `const result = receiver.method(${grouped});
      try { return result.value; } catch (error) { return error; }`],
    ['continuous', `try { return receiver.method(input.a?.b?.c?.d || input.a?.b?.e || null); }
      catch (error) { return error; }`],
  ];

  function trace(run, first, second, fault) {
    const events = [];
    const marker = new Error('observer');
    const step = event => {
      events.push(event);
      if (event === fault) throw marker;
    };
    const receiver = {};
    Object.defineProperty(receiver, 'method', {configurable: true, get() {
      step('callee');
      if (fault === 'noncallable') return 0;
      return function (value) {
        assert.equal(this, receiver);
        step('call');
        return {value};
      };
    }});
    const branch = (keys, readings, side) => {
      let current = readings.at(-1);
      for (let i = keys.length - 1; i >= 0; --i) {
        const next = current;
        const key = keys[i];
        current = readings[i] === null || readings[i] === undefined ? readings[i] :
          {get [key]() { step(`${side}.${key}`); return next; }};
      }
      return current;
    };
    const values = [branch(['b', 'c', 'd'], first, 'first'), branch(['b', 'e'], second, 'second')];
    let reads = 0;
    const input = {
      get key() { step('key'); return 'method'; },
      get a() {
        step(`a${reads}`);
        if (fault === 'replace' && reads === 0) Object.defineProperty(receiver, 'method', {
          value() { step('replacement'); return {value: 'replacement'}; },
        });
        return values[reads++];
      },
    };
    try {
      const value = run(receiver, input);
      return {events, value: value === marker ? 'caught observer' : value instanceof TypeError ? 'caught TypeError' : value};
    } catch (error) {
      if (error !== marker && !(error instanceof TypeError)) throw error;
      return {events, error: error === marker ? 'observer' : 'TypeError'};
    }
  }

  let comparisons = 0;
  for (const [name, body] of variants) {
    const code = `export function run(receiver, input) { ${body} }`;
    const {run: original} = await import('data:text/javascript,' + encodeURIComponent(code));
    for (const level of [0, 2]) {
      const output = join(root, `grouped-optional-${name}-O${level}`);
      const input = `${output}.js`, abc = `${output}.abc`;
      writeFileSync(input, code);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=18',
        `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(structure, [abc, output, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json')));
      const record = records.find(entry => entry.source_status !== 2);
      assert.ok(record?.source_complete, `${output} ${JSON.stringify(record?.source_failure)}`);
      const {run} = await import(pathToFileURL(join(output, record.source)));
      for (const first of [[1, 1, 1, 9], [1, 1, 1, 0], [1, 1, null, 9], [1, undefined, 1, 9], [null, 1, 1, 9]])
        for (const second of [[1, 1, 7], [1, undefined, 7], [null, 1, 7]]) {
          const {events} = trace(original, first, second);
          for (const fault of [undefined, 'noncallable', 'replace', ...new Set(events)]) {
            assert.deepEqual(trace(run, first, second, fault), trace(original, first, second, fault),
              `${name}/O${level}/${first}/${second}/${fault}`);
            ++comparisons;
          }
        }
    }
  }
  console.log(`Grouped optional arguments: ${comparisons} behavior comparisons passed`);
}

async function checkGroupedOptionalInvocations() {
  const short = 'input.current?.layer?.method';
  const variants = [
    {name: 'named', expression: `(${short})?.()`, depth: 1, key: 'layer'},
    {name: 'computed', expression: '(input.current?.[input.key]?.[input.name])?.()', depth: 1, key: 'layer'},
    {name: 'evaluated-base', expression: '(input.box()?.layer?.method)?.()', depth: 1, key: 'layer'},
    {name: 'continuous', expression: `${short}?.()`, depth: 1, key: 'layer'},
    {name: 'detached', expression: `(0, ${short})?.()`, depth: 1, key: 'layer'},
    ...[64, 200, 201, 400].map(depth => ({
      name: `depth-${depth}`, expression: `(input.current${'?.next'.repeat(depth)}?.method)?.()`,
      depth, key: 'next',
    })),
  ];

  function observe(run, {depth, key}, hidden, absence, fault) {
    const events = [];
    const marker = new Error('original');
    const step = event => { events.push(event); if (fault === event) throw marker; };
    let result = 'skipped';
    const receiver = {get method() {
      step('get method');
      if (hidden === 'method') return absence;
      if (hidden === 'noncallable') return 7;
      return function () {
        step('invoke');
        result = this === receiver ? 'receiver' : this === undefined ? 'detached' : 'other';
      };
    }};
    let current = receiver;
    for (let i = depth - 1; i >= 0; --i) {
      const next = hidden === i ? absence : current;
      current = {get [key]() { step(`get link ${i}`); return next; }};
    }
    const first = hidden === 'base' ? absence : current;
    const property = (label, name) => {
      step(`read ${label}`);
      return {[Symbol.toPrimitive]() { step(`convert ${label}`); return name; }};
    };
    const input = {
      get current() { step('read base'); return first; },
      box() { assert.equal(this, input); step('evaluate base'); return first; },
      get key() { return property('key', key); },
      get name() { return property('name', 'method'); },
      after() { step('after'); return result; },
    };
    try {
      return {events, result: run(input)};
    } catch (error) {
      if (error === marker || error instanceof TypeError)
        return {events, error: error === marker ? 'original' : 'TypeError'};
      throw error;
    }
  }

  let comparisons = 0;
  for (const variant of variants) {
    const code = `export function run(input) { ${variant.expression}; return input.after(); }`;
    const {run: original} = await import('data:text/javascript,' + encodeURIComponent(code));
    for (const api of [14, 24]) for (const level of [0, 2]) {
      const label = `guarded-joined-${variant.name}-${api}-O${level}`;
      const output = join(root, label);
      const source = `${output}.js`, abc = `${output}.abc`;
      writeFileSync(source, code);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', `--target-api-version=${api}`,
        `--opt-level=${level}`, `--record-name=${label}`, `--source-file=${label}.js`, `--output=${abc}`, source]);
      execFileSync(structure, [abc, output, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(entry => entry.source_status !== 2);
      assert.ok(record?.source_complete, `${label} ${JSON.stringify(record?.source_failure)}`);
      const {run} = await import(pathToFileURL(join(output, record.source)));
      const positions = new Set([0, Math.floor(variant.depth / 2), variant.depth - 1]);
      for (const hidden of [undefined, 'base', 'method', 'noncallable', ...positions]) {
        for (const absence of [null, undefined]) {
          const trace = observe(original, variant, hidden, absence);
          const faults = trace.events.filter(event => !event.startsWith('get link') ||
            positions.has(Number(event.slice('get link '.length))));
          for (const fault of [undefined, ...faults]) {
            assert.deepEqual(observe(run, variant, hidden, absence, fault),
              observe(original, variant, hidden, absence, fault), `${label}/${hidden}/${absence}/${fault}`);
            ++comparisons;
          }
        }
      }
    }
  }
  console.log(`Grouped optional invocations: ${comparisons} behavior comparisons passed`);
}

try {
  await checkGroupedOptionalInvocations();
  await checkGroupedOptionalArguments();
  await checkOptionalLiteralArguments();
  await checkEnclosingJoinArguments();
  await checkFieldArmsWithDiscardedEffects();
  await checkEarlierEagerArguments();
  await checkGuardedCallsInSelectedArguments();
  await checkClosedArgumentOperands();
  await checkIndexedArrayReferences();
  await checkPhasedPostfixReferenceArguments();
  await checkNestedShortCircuitDecision();
  await checkLateSealedArguments();
  await checkSequentialSelections();
  await checkPostfixReferenceArguments();
  await checkSharedArmLiterals();
  await checkSharedArmReferences();
  for (const form of ['retained-nested', 'retained', 'concat', 'direct'])
    await checkSelectionCallObservations(form);
  await checkSavedPredicateOperands();
  await checkSelectionChain();
  await checkImportArguments();
  for (const {name, predicate, callee = 'widget.render', arms = 'input.yes : input.no', deferred} of cases) {
    const input = join(root, `${name}.js`);
    const expression = `${callee}(${predicate} ? ${arms}, input.tail)`;
    const code = `export function run(widget, input) { return ${deferred ? `() => ${expression}` : expression}; }`;
    writeFileSync(input, code);
    const {run: original} = await import('data:text/javascript,' + encodeURIComponent(code));
    for (const api of [12, 18]) for (const level of [0, 2]) {
      const label = `${name}-${api}-O${level}`;
      const output = join(root, label);
      const abc = `${output}.abc`;
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js',
        `--target-api-version=${api}`, `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(structure, [abc, output, '--value-source']);
      const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = manifest.records.find(entry => entry.source_status !== 2);
      assert.ok(record?.source_complete, `${label} ${JSON.stringify(record?.source_failure)}`);
      const {run} = await import(pathToFileURL(join(output, record.source)));
      if (deferred) {
        const metadata = JSON.parse(readFileSync(join(output, record.metadata), 'utf8'));
        const target = metadata.methods.find(method => method.initial_kind === 'arrow').entity;
        const contextual = JSON.parse(execFileSync(semantic, [abc, String(target), '--function-source']));
        const {positions} = JSON.parse(readFileSync(join(output, record.method_positions), 'utf8'));
        assert.equal(contextual.source_complete, true);
        assert.equal(contextual.source_form, 'record');
        assert.equal(contextual.record, record.entity);
        assert.equal(contextual.requested_method, target);
        assert.equal(contextual.source, readFileSync(join(output, record.source), 'utf8'));
        assert.ok(contextual.method_positions.length > 0);
        assert.deepEqual(contextual.method_positions, positions.filter(span => span.method === target));
      }
      for (const values of [[1, 1, 1, 1], [0, 0, 0, 0], [null, undefined, 1, 0],
        [1, 1, 1, 0], [1, 0, 1, 0], [0, 1, 1, 1], ['undefined property', 1, 1, 1],
        [null, undefined, 1, 0, true], ['undefined property', 0, 1, 0, true]])
        for (const fault of [undefined, 'callee', 'noncallable', 'leading', 'key', 'read 1', 'read 2',
          'get a', 'get b', 'coerce a', 'coerce b', 'coerce d', 'replace', 'replace inner', 'yes', 'no',
          'tail', 'call', 'ready', 'inner key', 'inner callee', 'inner call'])
          assert.deepEqual(observe(run, values, fault, deferred), observe(original, values, fault, deferred),
            `${label} ${values} ${fault}`);
    }
  }
} finally {
  rmSync(root, {recursive: true, force: true});
}
