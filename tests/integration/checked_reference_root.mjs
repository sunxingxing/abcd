import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, compiler, fixture] = process.argv.slice(2);
const oracle = await import('data:text/javascript,' + encodeURIComponent(readFileSync(fixture, 'utf8')));
const directory = mkdtempSync(join(tmpdir(), 'abcd-checked-reference-root-'));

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
    for (const api of [12, 18]) for (const opt of [0, 2]) {
      const label = `${name}-${api}-O${opt}`;
      const output = join(directory, `carried-${label}`), abc = `${output}.abc`;
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', `--target-api-version=${api}`,
        `--opt-level=${opt}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--value-source']);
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

const message = '"prefix:" + (error?.message || "") + ""';
const catches = {
  member: `try { return callback(input); } catch (error) { return sink.emit(tag.key, ${message}); }`,
  computed: `try { return callback(input); } catch (error) { return sink[key](tag.key, ${message}); }`,
  nullish: `try { return callback(input); } catch (error) { return sink.emit(tag.key, ${message.replace('||', '??')}); }`,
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
      return at('invoke', args);
    });
  }};
  const tag = {get key() {
    Object.defineProperty(target, 'emit', {get: () => assert.fail('callee reread after its first argument')});
    return at('tag', 'tag');
  }};
  const payload = value === null ? null : {get message() {
    if (value === 'object') return at('message', {[Symbol.toPrimitive]() { return at('convert', 'object'); }});
    return at('message', value);
  }};
  const key = {[Symbol.toPrimitive]() { return at('key', 'emit'); }};
  const callback = () => { log.push('callback'); throw payload; };
  const input = kind === 'iteration' ? {[Symbol.iterator]() {
    return at('iterator', {next: () => at('next', {done: false, value: [17, 23]}),
      return: () => at('close', {})});
  }} : 0;
  const invoke = call => {
    try { return {value: call(input)}; }
    catch (error) {
      assert.ok(error === marker || error instanceof ReferenceError);
      return {threw: error === marker ? 'original' : error.name};
    }
  };
  bind(target);
  let early;
  const after = make(tag, callback, run => { early = invoke(run); }, key);
  return {early, late: invoke(after), log};
}

try {
  await checkCarriedReferences();
  let compared = 0;
  for (const api of [12, 24]) for (const opt of [0, 2]) {
    const name = `api${api}-O${opt}`;
    const abc = join(directory, `${name}.abc`), out = join(directory, name);
    execFileSync(compiler, ['--module', '--merge-abc', `--target-api-version=${api}`,
      `--opt-level=${opt}`, '--output', abc, fixture]);
    execFileSync(engine, [abc, out, '--value-source']);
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
  for (const api of [12, 18]) {
    const output = join(directory, `caught-api${api}-O2`);
    const abc = `${output}.abc`;
    execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', `--target-api-version=${api}`,
      '--opt-level=2', `--output=${abc}`, input]);
    execFileSync(engine, [abc, output, '--value-source']);
    const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
    const record = records.find(row => row.source_status !== 2);
    assert.ok(record?.source_complete && record.method_positions, JSON.stringify(record));
    const module = pathToFileURL(join(output, record.source));
    writeFileSync(new URL('dep.js', module), `export {sink} from ${JSON.stringify(pathToFileURL(dependency).href)};`);
    const actual = await import(module);
    for (const kind of Object.keys(catches)) for (const value of [null, undefined, 0, false, '', 'value', 'object']) {
      for (const fault of [undefined, 'member', 'key', 'tag', 'message', 'convert', 'invoke', 'close']) {
        assert.deepEqual(observeCatch(actual[kind], bind, kind, value, fault),
          observeCatch(expected[kind], bind, kind, value, fault), `${kind}/API${api}/${value}/${fault}`);
        ++checkedCatches;
      }
    }
  }
  console.log(`${checkedCatches} checked Reference and selection comparisons in catch`);
} finally { rmSync(directory, {recursive: true, force: true}); }
