// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, compiler, fixture, build] = process.argv.slice(2);
const oracle = await import('data:text/javascript,' + encodeURIComponent(readFileSync(fixture, 'utf8')));
const directory = mkdtempSync(join(build, 'abcd-checked-reference-root-'));
const decompile = (abc, output) => execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);

function observe(setup, method, chosen, reassign, failAt) {
  const log = [], marker = {};
  const event = (name, ...args) => {
    log.push([name, ...args]);
    if (name === failAt) throw marker;
  };
  let set;
  const replacement = {
    get itemKey() { event('replacement value'); return 'replacement'; },
  };
  const receiver = {get indexOf() {
    event('getter');
    if (reassign) set(replacement);
    return function (value) { event('call', this === receiver, value); return value === 'initial' ? 0 : -1; };
  }};
  const initial = {
    get alwaysArray() { event('base'); return receiver; },
    get itemKey() { event('original value'); return 'initial'; },
  };
  const helper = {get isArray() {
    event('predicate getter');
    return function (value) { event('predicate', this === helper, value === receiver); return chosen; };
  }};
  const key = {[Symbol.toPrimitive]() { event('key coercion'); return 'item'; }};
  const observed = value => value === marker ? 'user exception' : value === receiver ? 'receiver' :
    value instanceof ReferenceError ? value.name : value;
  const result = setup((comparison, branch, shortCircuit, replace) => {
    set = replace;
    const early = {comparison, branch, shortCircuit};
    log.push(['early', observed(early[method](key))]);
  }, initial, helper);
  log.push(['late', observed(result[method](key))]);
  return log;
}

function observeCarriedReference(collect, choice, fault) {
  const events = [], callbacks = [], failure = {};
  const step = (name, ...args) => {
    events.push([name, ...args]);
    if (name === fault) throw failure;
  };
  const outer = {get send() {
    step('get send');
    return function (...args) { assert.equal(this, outer); step('send', ...args); };
  }};
  const inner = {get pick() {
    step('get pick');
    return function (i) {
      assert.equal(this, inner);
      step('pick', i);
      if (fault === 'replace') Object.defineProperty(outer, 'send', {value(...args) { step('replacement', ...args); }});
      return i + 10;
    };
  }};
  const items = [0, 1, 2].map(i => ({i, get title() { step('title', i); return choice; }}));
  const renderer = {
    skip(item) { return item.i !== 1; },
    load(value) { step('load', typeof value === 'number' ? value : value.i); return 29; },
    keep(callback) { callbacks.push(callback); callback(choice); },
  };
  const tryCall = fn => {
    try { events.push(['return', fn()]); }
    catch (error) { assert.equal(error, failure); events.push(['throw']); }
  };
  tryCall(() => collect(items, outer, inner, renderer));
  for (const callback of callbacks.reverse()) tryCall(() => callback(choice));
  return events;
}

async function checkCarriedReferences() {
  const cases = [
    ['cached', "const saved = renderer.load(i); return outer.send(inner.pick(i), items[i].title ?? '', saved);"],
    ['property', "return outer.send(inner.pick(i), items[i].title ?? '');"],
    ['parameter', "const saved = renderer.load(items[i]); return outer.send(inner.pick(i), choice ?? '', saved);"],
  ];
  let compared = 0;
  for (const [name, body] of cases) {
    const source = `export function collect(items, outer, inner, renderer) {
      for (let i = 0; i < items.length; ++i) {
        const item = items[i];
        if (renderer.skip(item)) renderer.keep(choice => { ${body} });
        else {
          let value = renderer.load(item);
          renderer.keep(() => value);
        }
      }
    }`;
    const expected = await import('data:text/javascript,' + encodeURIComponent(source));
    const input = join(directory, `carried-${name}.js`);
    writeFileSync(input, source);
    for (const api of [12, 18]) for (const opt of [0, 1, 2]) {
      const label = `${name}-${api}-O${opt}`;
      const output = join(directory, `carried-${label}`), abc = `${output}.abc`;
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', `--target-api-version=${api}`,
        `--opt-level=${opt}`, `--output=${abc}`, input]);
      decompile(abc, output);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      assert.ok(record?.source_complete, `${label} ${JSON.stringify(record?.source_failure)}`);
      const actual = await import(pathToFileURL(join(output, record.source)));
      for (const choice of [undefined, null, false, 0, '', 'title'])
        for (const fault of [null, 'get send', 'get pick', 'pick', 'title', 'load', 'send', 'replace']) {
          assert.deepEqual(observeCarriedReference(actual.collect, choice, fault),
            observeCarriedReference(expected.collect, choice, fault), `${label} ${choice} ${fault}`);
          ++compared;
        }
    }
  }
  console.log(`${compared} carried checked Reference comparisons`);
}

async function observeCheckedArm(setup, chosen, fault) {
  const events = [], marker = {};
  const note = name => {
    events.push(name);
    if (name === fault) throw marker;
  };
  let reads = 0, setTarget;
  const replacement = {
    get folder() { note('replacement folder'); return {get name() { note('replacement name'); return 'later'; }}; },
    get send() { assert.fail('the callee was read again'); },
  };
  const initial = {
    get first() { note('first argument'); return 9; },
    get folder() {
      note(`folder ${++reads}`);
      if (reads === 1 && fault === 'replace') setTarget(replacement);
      return {get name() { note(`name ${reads}`); return reads === 1 ? chosen : 'second'; }};
    },
    get send() {
      note('member lookup');
      return function (...args) {
        assert.equal(this, initial);
        note('invoke');
        return args;
      };
    },
  };
  const key = { [Symbol.toPrimitive]() { note(`key ${reads}`); return 'name'; } };
  const report = error => {
    assert.ok(error === marker || error instanceof ReferenceError);
    const result = error === marker ? 'marker' : error.name;
    events.push(result);
    return result;
  };
  let early;
  const [run, replace] = setup(callback => { early = callback('value', key); }, initial, report);
  setTarget = replace;
  await early;
  const late = await run('value', key);
  return {events, late};
}

async function checkCheckedArms() {
  const named = "target.folder.name === '' ? '' : target.folder.name";
  const computed = "target.folder[key] === '' ? '' : target.folder[key]";
  const cases = [
    ['named', '', `target.send(${named}, value, 1, 2, 3)`],
    ['computed', 'async ', `await target.send(${computed}, value, 1, 2, 3)`],
    ['earlier', 'async ', `await target.send(target.first, ${named}, value, 2, 3)`],
  ];
  let compared = 0;
  for (const [name, modifier, body] of cases) {
    const source = `export function setup(probe, initial, report) {
      ${modifier}function run(value, key) {
        try { return ${body}; } catch (error) { return report(error); }
      }
      probe(run);
      let target = initial;
      return [run, next => { target = next; }];
    }`;
    const input = join(directory, `checked-arm-${name}.js`);
    writeFileSync(input, source);
    const expected = (await import('data:text/javascript,' + encodeURIComponent(source))).setup;
    for (const api of [12, 18]) for (const opt of [0, 1, 2]) {
      const label = `checked-arm-${name}-${api}-O${opt}`;
      const output = join(directory, label), abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', `--target-api-version=${api}`,
        `--opt-level=${opt}`, `--output=${abc}`, input]);
      decompile(abc, output);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(entry => entry.source_status !== 2);
      assert.ok(record?.source_complete, `${label} ${JSON.stringify(record?.source_failure)}`);
      const actual = (await import(pathToFileURL(join(output, record.source)))).setup;
      for (const choice of ['', 'first']) for (const fault of [null, 'member lookup', 'first argument',
        'folder 1', 'folder 2', 'key 1', 'key 2', 'name 1', 'name 2', 'invoke', 'replace']) {
        assert.deepEqual(await observeCheckedArm(actual, choice, fault),
          await observeCheckedArm(expected, choice, fault), `${label}/${choice}/${fault}`);
        ++compared;
      }
    }
  }
  console.log(`${compared} checked selection arm comparisons`);
}

async function checkNestedReferences() {
  const dependency = join(directory, 'nested-values.mjs');
  writeFileSync(dependency, `export let log, codec;
    export function bind(logger, serializer) { log = logger; codec = serializer; }
    export function replace(serializer) { codec = serializer; }`);
  const {bind, replace} = await import(pathToFileURL(dependency));
  const fields = ['start', 'end', 'extra', 'tail'];
  const observe = async (setup, variant) => {
    const events = [], failure = new Error(variant.fault);
    const event = (name, value) => {
      events.push([name, value]);
      if (name === variant.fault) throw failure;
      return value;
    };
    const serializer = index => {
      const self = {get stringify() {
        event('stringify-' + index);
        return function(value) {
          assert.equal(this, self);
          event('invoke-' + index, value);
          replace(serializer(index + 1));
          return {[Symbol.toPrimitive](hint) { return event('convert-' + index, hint); }};
        };
      }};
      return self;
    };
    const logger = {get info() {
      event('member');
      return function(...args) {
        assert.equal(this, logger);
        return event('log', args);
      };
    }, error(tag, message) { event('catch', [tag, message]); }};
    bind(logger, serializer(0));
    const input = {get metadata() {
      event('metadata');
      return {get metrics() { return event('metrics', variant.input === 'empty' ? null :
        Object.fromEntries(fields.map((key, i) => [key, i]))); }};
    }};
    const selected = variant.input === 'absent' ? null : input;
    const load = value => {
      event('load');
      return variant.input === 'reject' ? Promise.reject(failure) : Promise.resolve(value);
    };
    const check = async callback => {
      try { return ['return', await callback(selected)]; }
      catch (error) { return ['throw', error === failure ? 'injected' : error.name]; }
    };
    let early;
    const tag = variant.embedded ? {
      [Symbol.toPrimitive](hint) {
        Object.defineProperty(logger, 'info', {value() { return event('new callee'); }});
        return event('convert tag', hint);
      },
    } : 'tag';
    const run = setup(callback => { if (variant.early) early = check(callback); },
      () => { event('init tag'); return tag; }, load);
    return {early: await early, late: await check(run), events};
  };
  let compared = 0;
  for (const [count, embedded] of [[1, false], [2, false], [4, false], [1, true]]) {
    const operands = fields.slice(0, count).map(field => `codec.stringify(value?.metadata.metrics?.${field})`);
    // The captured binding can still be in its TDZ during expose(). Its
    // conversion occurs between the outer getter and the nested reference.
    const body = embedded ? `const value = input;
          try { return log.info("" + tag + "," + value?.metadata + "," + codec.stringify(value?.metrics) + ""); }
          catch (error) { return log.error("caught", error.name); }` :
        `let value = null;
          try { value = await load(input); } catch (error) { log.error(tag, error.message); }
          return log.info(tag, "prefix: " + ${operands.join(' + "; " + ')} + "");`;
    const source = `import {log, codec} from "./nested-values.mjs";
      export function setup(expose, initialize, load) {
        async function run(input) {
          ${body}
        }
        expose(run);
        const tag = initialize();
        return run;
      }`;
    const fixture = embedded ? 'nested-checked-expression' : `nested-${count}`;
    const input = join(directory, fixture + '.mjs');
    writeFileSync(input, source);
    const expected = (await import(pathToFileURL(input))).setup;
    const faults = [undefined, 'member', 'metadata', 'metrics', 'load', 'log'];
    if (embedded) faults.push('convert tag');
    for (let i = 0; i < count; ++i) faults.push(`stringify-${i}`, `invoke-${i}`, `convert-${i}`);
    for (const opt of [0, 1, 2]) {
      const output = join(directory, `${fixture}-O${opt}`), abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=24',
        `--opt-level=${opt}`, `--output=${abc}`, input]);
      decompile(abc, output);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const [record] = records.filter(row => row.source_status !== 2);
      assert.equal(record?.source_status, 0, JSON.stringify(record?.source_failure));
      const module = pathToFileURL(join(output, record.source));
      writeFileSync(new URL('nested-values.mjs', module),
        `export { log, codec } from ${JSON.stringify(pathToFileURL(dependency).href)};`);
      const actual = (await import(module)).setup;
      for (const input of ['normal', 'empty', 'absent', 'reject']) for (const early of [false, true])
        for (const fault of faults) {
          const variant = {input, early, fault, embedded};
          assert.deepEqual(await observe(actual, variant), await observe(expected, variant), JSON.stringify(variant));
          ++compared;
        }
    }
  }
  console.log(`${compared} checked and nested Reference comparisons`);
}

const message = '"prefix:" + (error?.message || "") + ""';
const catches = {
  member: `try { return callback(input); } catch (error) { return sink.emit(tag.key, ${message}); }`,
  computed: `try { return callback(input); } catch (error) { return sink[key](tag.key, ${message}); }`,
  nullish: `try { return callback(input); } catch (error) { return sink.emit(tag.key, ${message.replace('||', '??')}); }`,
  lexical: `try { return callback(input); } catch (error) {
    return sink.emit(tag, "prefix:" + (error.message || error.code) + "");
  }`,
  iteration: `try { for (const entry of input) callback(entry[0], entry[1]); }
    catch (error) { sink.emit(tag.key, ${message}); } return false;`,
};

function observeCatch(make, bind, kind, value, fault) {
  const log = [], marker = {};
  const at = (event, result) => {
    log.push(event);
    if (event === fault) throw marker;
    return result;
  };
  const target = {get emit() {
    return at('member', function (...args) {
      assert.equal(this, target);
      return at('invoke', args.map(argument => argument === tag ? 'tag object' : argument));
    });
  }};
  const tag = {get key() {
    Object.defineProperty(target, 'emit', {get: () => assert.fail('callee reread after its first argument')});
    return at('tag', 'tag');
  }};
  const payload = value === null ? null : {get message() {
    if (fault === 'replacement') Object.defineProperty(target, 'emit', {
      get: () => assert.fail('callee reread after the fallback starts'),
    });
    if (value === 'object') return at('message', {[Symbol.toPrimitive]() { return at('convert', 'object'); }});
    return at('message', value);
  }, get code() { return at('code', 'fallback'); }};
  const key = {[Symbol.toPrimitive]() { return at('key', 'emit'); }};
  const callback = () => { log.push('callback'); throw payload; };
  const input = kind === 'iteration' ? {[Symbol.iterator]() {
    return at('iterator', {next: () => at('next', {done: false, value: [17, 23]}),
      return: () => at('close', {})});
  }} : 0;
  const invoke = call => {
    try { return {value: call(input)}; }
    catch (error) {
      assert.ok(error === marker || error instanceof ReferenceError || (value === null && error instanceof TypeError));
      return {threw: error === marker ? 'original' : error.name};
    }
  };
  bind(target);
  let early;
  const after = make(tag, callback, run => { early = invoke(run); }, key);
  return {early, late: invoke(after), log};
}

try {
  await checkCheckedArms();
  await checkCarriedReferences();
  let compared = 0;
  for (const api of [12, 24]) for (const opt of [0, 1, 2]) {
    const name = `api${api}-O${opt}`;
    const abc = join(directory, `${name}.abc`), out = join(directory, name);
    execFileSync(compiler, ['--module', '--merge-abc', `--target-api-version=${api}`,
      `--opt-level=${opt}`, '--output', abc, fixture]);
    decompile(abc, out);
    const {records} = JSON.parse(readFileSync(join(out, 'manifest.json'), 'utf8'));
    const [record] = records.filter(row => row.source_status !== 2);
    assert.equal(record?.source_complete, true, JSON.stringify(record));
    const actual = await import(pathToFileURL(join(out, record.source)));
    for (const method of ['comparison', 'branch', 'shortCircuit']) {
      for (const chosen of [false, true]) for (const reassign of [false, true]) {
        for (const failure of [undefined, 'predicate getter', 'base', 'predicate', 'getter',
          'key coercion', 'original value', 'replacement value', 'call']) {
          const args = [method, chosen, reassign, failure];
          assert.deepEqual(observe(actual.setup, ...args), observe(oracle.setup, ...args), `${name}/${args.join('/')}`);
          ++compared;
        }
      }
    }
  }
  console.log(`${compared} checked Reference trace comparisons`);

  const input = join(directory, 'caught-references.js');
  const dependency = join(directory, 'dep.js');
  const source = 'import {sink} from "./dep.js";\n' + Object.entries(catches).map(([name, body]) => `
    export function ${name}(initial, callback, expose, key) {
      function run(input) { ${body} }
      expose(run);
      const tag = initial;
      return run;
    }`).join('\n');
  writeFileSync(input, source);
  writeFileSync(dependency, 'export let sink; export function bind(value) { sink = value; }');
  const expected = await import(pathToFileURL(input));
  const {bind} = await import(pathToFileURL(dependency));
  let checkedCatches = 0;
  for (const optimization of [1, 2]) for (const api of [12, 18]) {
    const output = join(directory, `caught-api${api}-O${optimization}`);
    const abc = `${output}.abc`;
    execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', `--target-api-version=${api}`,
      `--opt-level=${optimization}`, `--output=${abc}`, input]);
    decompile(abc, output);
    const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
    const record = records.find(row => row.source_status !== 2);
    assert.ok(record?.source_complete && record.method_positions, JSON.stringify(record));
    const module = pathToFileURL(join(output, record.source));
    writeFileSync(new URL('dep.js', module), `export {sink} from ${JSON.stringify(pathToFileURL(dependency).href)};`);
    const actual = await import(module);
    for (const kind of Object.keys(catches)) for (const value of [null, undefined, 0, false, '', 'value', 'object']) {
      for (const fault of [undefined, 'member', 'key', 'tag', 'message', 'convert', 'invoke', 'close', 'code', 'replacement']) {
        assert.deepEqual(observeCatch(actual[kind], bind, kind, value, fault),
          observeCatch(expected[kind], bind, kind, value, fault), `${kind}/API${api}/${value}/${fault}`);
        ++checkedCatches;
      }
    }
  }
  console.log(`${checkedCatches} checked Reference and selection comparisons in catch`);
  await checkNestedReferences();
} finally { rmSync(directory, {recursive: true, force: true}); }
