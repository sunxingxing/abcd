// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {readFileSync, writeFileSync, mkdtempSync, rmSync} from 'node:fs';
import {dirname, join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, compiler, build] = process.argv.slice(2);
const directory = mkdtempSync(join(build, 'abcd-phased-literal-field-root-'));
const stringify = JSON.stringify;
const originalStringify = Object.getOwnPropertyDescriptor(JSON, 'stringify');

function fixture(receiver, observed) {
  const data = `${receiver}.stringify({code: error?.code, message: error?.message})`;
  const result = observed
    ? `const result = {code: codes.EXCEPTION};
      cfg.observe(result);
      result.data = ${data};
      return result;`
    : `return {code: codes.EXCEPTION, data: ${data}};`;
  return `import {codes, logger, category} from './settings.mjs';
export class Executor {
  async execute(cfg) {
    try {
      if (cfg.guard.check({name: cfg.info?.name ?? "", index: cfg.info?.index ?? 0})) {
        return {code: codes.DENIED};
      }
    } catch (error) {
      logger.error(category, "error: " + error?.message + "");
      ${result}
    }
  }
}`;
}

async function observe(Executor, initialize, receiver, mode, fault) {
  const events = [];
  const marker = new Error(fault);
  const event = (name, value) => {
    events.push(name);
    if (name === fault) throw marker;
    return value;
  };
  const codec = receiver === 'JSON' ? JSON : {};
  const logger = {get error() { return event('logger lookup', function (category, message) {
    assert.equal(this, logger);
    event(['logger call', category, message]);
  }); }};
  const error = {
    get code() {
      Object.defineProperty(codec, 'stringify', {configurable: true, value() { return event('replacement'); }});
      return event('error code', 12);
    },
    get message() { return event('error message', 'problem'); },
  };
  const guard = {get check() { return event('guard lookup', function (fields) {
    assert.equal(this, guard);
    event(['guard call', fields]);
    if (mode === 'early') return true;
    if (mode === 'normal') return false;
    throw mode === 'null' ? null : mode === 'undefined' ? undefined : error;
  }); }};
  let infoReads = 0;
  const cfg = {
    guard,
    get codecs() { return event('codec receiver', codec); },
    get info() {
      const index = ++infoReads;
      return event(`info ${index}`, index === 1 ? null : {get index() { return event('index', 3); }});
    },
    observe(result) {
      event(['observe', Object.keys(result)]);
      Object.defineProperty(result, 'data', {configurable: true, set(value) {
        event('external setter');
        Object.defineProperty(result, 'data', {value, enumerable: true});
      }});
    },
  };
  initialize(logger, {
    get DENIED() { return event('denied', 0); },
    get EXCEPTION() { return event('exception code', 7); },
  });
  Object.defineProperty(codec, 'stringify', {configurable: true, get() {
    return event('codec lookup', function (fields) {
      assert.equal(this, codec);
      return event(['codec call', Object.keys(fields)], stringify(fields));
    });
  }});
  try {
    const value = await new Executor().execute(cfg);
    return {events, value, keys: value && Object.keys(value)};
  } catch (error) {
    assert.equal(error, marker);
    return {events, thrown: true};
  } finally {
    Object.defineProperty(JSON, 'stringify', originalStringify);
  }
}

const faults = ['', 'guard lookup', 'info 2', 'logger lookup', 'exception code',
  'codec receiver', 'codec lookup', 'error code', 'error message', 'external setter'];

async function observeLiteralRoot(run, flag, fault) {
  const trace = [];
  const marker = {};
  const event = (name, value) => {
    trace.push(name);
    if (name === fault) throw marker;
    return value;
  };
  const target = {
    finish(value) {
      assert.equal(this, target);
      trace.push(['properties', value && Object.keys(value), value]);
      return event('finish', value?.background?.item);
    },
    caught(error) { assert.equal(error, marker); return event('caught', 'recovered'); },
  };
  const fields = {
    get left() { return event('left', 11); },
    get right() { return event('right', 23); },
    touch() { assert.equal(this, fields); event('touch'); },
  };
  const wait = async () => { event('await'); await Promise.resolve(); trace.push('resume'); };
  try {
    return {trace, value: await run(target, flag, fields, wait)};
  } catch (error) {
    assert.equal(error, marker);
    return {trace, thrown: true};
  }
}

async function compareLiteralRoots() {
  const field = 'flag ? {id: 3, params: [], item: fields.left} : {id: 4, params: [], item: fields.right}';
  const literal = `{background: ${field}}`;
  const cases = {
    discarded: `await wait(); (${literal}); return target.finish();`,
    unused: `try { await wait(); const unused = ${literal}; return target.finish(); }
      catch (error) { return target.caught(error); }`,
    other_fields: `await wait(); ({header: 7, background: ${field}, tail: 9}); return target.finish();`,
    observed: `await wait(); const settings = ${literal}; fields.touch(); return target.finish(settings);`,
  };
  for (const [name, body] of Object.entries(cases)) {
    const source = `export async function run(target, flag, fields, wait) { ${body} }`;
    const input = join(directory, `root_${name}.js`);
    writeFileSync(input, source);
    const before = (await import(`data:text/javascript,${encodeURIComponent(source)}`)).run;
    for (const opt of [0, 1, 2]) {
      const label = `root_${name}-O${opt}`;
      const out = join(directory, label);
      const abc = `${out}.abc`;
      execFileSync(compiler, ['--module', '--merge-abc', '--target-api-version=24', `--opt-level=${opt}`,
        `--output=${abc}`, input]);
      execFileSync(engine, [abc, out, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(out, 'manifest.json'), 'utf8'));
      const row = records.find(record => record.source_status !== 2);
      assert.ok(row?.source_complete, `${label} ${stringify(row?.source_failure)}`);
      const after = (await import(pathToFileURL(join(out, row.source)))).run;
      for (const flag of [true, false, null]) for (const fault of ['', 'await', 'left', 'right', 'touch', 'finish']) {
        assert.deepEqual(await observeLiteralRoot(after, flag, fault),
          await observeLiteralRoot(before, flag, fault), `${label} ${flag} ${fault}`);
      }
    }
  }
}

const awaitedArray = '[target.first(), await api.load(input), target.last()]';
const awaitedLiterals = {
  array: awaitedArray,
  consecutive: '[target.first(), await api.load(input), await api.load(input), target.last()]',
  object: '{flag: target.first(), value: await api.load(input), tail: target.last()}',
};

function awaitedLiteralSource(literal) {
  return `import {api, log} from './deps.mjs';
const label = 'send';
export async function run(target, input) {
  let saved = -1;
  try {
    saved = target.before(input);
    const item = ${literal};
    return await target.send(item);
  } catch (error) {
    log.info(label, 'msg:' + error?.code + ':' + error?.message + '', saved);
    return saved;
  }
}`;
}

async function observeAwaitedLiteral(run, initialize, fault) {
  const events = [];
  const marker = {code: 'failure', message: fault};
  const input = {value: 19};
  const event = (name, result) => {
    events.push(name);
    if (name === fault) throw marker;
    return result;
  };
  let count = 0;
  const api = {get load() {
    const index = ++count;
    return event(`get load ${index}`, function (argument) {
      assert.equal(this, api);
      assert.equal(argument, input);
      return event(`load ${index}`, {get then() {
        return event(`then getter ${index}`, function (resolve, reject) {
          events.push(`then call ${index}`);
          if (fault === `reject ${index}`) reject(marker);
          else resolve(input);
        });
      }});
    });
  }};
  const target = {
    before(value) { assert.equal(value, input); return event('before', 27); },
    first() { return event('first', 5); },
    last() { return event('last', 14); },
    get send() {
      return event('get send', function (item) {
        assert.equal(this, target);
        const captured = Array.isArray(item) ? item : [item.flag, item.value, item.tail];
        assert.ok(captured.slice(1, -1).every(value => value === input));
        events.push(['item', Object.keys(item), captured.map(value => value === input ? 'original' : value)]);
        return event('send', 42);
      });
    },
  };
  const log = {get info() {
    return event('get info', function (label, message, saved) {
      assert.equal(this, log);
      events.push(['info', label, message, saved]);
      event('info call');
    });
  }};
  initialize(api, log);
  try {
    return {events, result: await run(target, input)};
  } catch (error) {
    assert.equal(error, marker);
    return {events, thrown: true};
  }
}

async function compareAwaitedLiterals() {
  let comparisons = 0;
  for (const [name, literal] of Object.entries(awaitedLiterals)) {
    const source = awaitedLiteralSource(literal);
    const input = join(directory, `awaited_${name}.js`);
    writeFileSync(input, source);
    for (const opt of [0, 1, 2]) {
      const label = `awaited_${name}-O${opt}`;
      const out = join(directory, label);
      const abc = out + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=18',
        `--opt-level=${opt}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, out, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(out, 'manifest.json'), 'utf8'));
      const row = records.find(record => record.source_status !== 2);
      assert.ok(row?.source_complete, `${label} ${stringify(row?.source_failure)}`);
      const emitted = join(out, row.source);
      const original = join(dirname(emitted), 'original.mjs');
      const deps = join(dirname(emitted), 'deps.mjs');
      writeFileSync(original, source);
      writeFileSync(deps, `export let api, log;
export function initialize(service, logger) { api = service; log = logger; }`);
      const {initialize} = await import(pathToFileURL(deps));
      const {run: before} = await import(pathToFileURL(original));
      const {run: after} = await import(pathToFileURL(emitted));
      for (const fault of ['', 'before', 'first', 'get load 1', 'load 1', 'then getter 1', 'reject 1',
        'get load 2', 'load 2', 'then getter 2', 'reject 2', 'last', 'get send', 'send']) {
        assert.deepEqual(await observeAwaitedLiteral(after, initialize, fault),
          await observeAwaitedLiteral(before, initialize, fault), `${label} ${fault}`);
        ++comparisons;
      }
      if (name === 'array' && opt === 2) {
        const moved = join(dirname(emitted), 'moved.mjs');
        writeFileSync(moved, source.replace(`const item = ${awaitedArray};`,
          'const loaded = await api.load(input); const item = [target.first(), loaded, target.last()];'));
        const {run: reordered} = await import(pathToFileURL(moved));
        assert.notDeepEqual(await observeAwaitedLiteral(reordered, initialize, 'reject 1'),
          await observeAwaitedLiteral(before, initialize, 'reject 1'));
      }
    }
  }
  console.log(stringify({awaitedLiteralComparisons: comparisons, detectedMutations: 1}));
}

try {
  for (const [name, receiver, observed] of [
    ['global', 'JSON', false], ['member', 'cfg.codecs', false], ['observed', 'cfg.codecs', true],
  ]) {
    const source = fixture(receiver, observed);
    const input = join(directory, `${name}.js`);
    writeFileSync(input, source);
    for (const api of [18, 24]) for (const opt of [0, 1, 2]) {
      const label = `${name}-API${api}-O${opt}`;
      const out = join(directory, label);
      const abc = `${out}.abc`;
      execFileSync(compiler, ['--module', '--merge-abc', '--record-name=case', `--target-api-version=${api}`,
        `--opt-level=${opt}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, out, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(out, 'manifest.json'), 'utf8'));
      const row = records.find(record => record.source_status !== 2);
      assert.ok(row?.source_complete, `${label} ${stringify(row?.source_failure)}`);
      const emitted = join(out, row.source);
      const original = join(dirname(emitted), 'original.mjs');
      const settings = join(dirname(emitted), 'settings.mjs');
      writeFileSync(original, source);
      writeFileSync(settings, `export let logger, codes;
export const category = 'test';
export function initialize(log, status) { logger = log; codes = status; }`);
      const {initialize} = await import(pathToFileURL(settings));
      const before = (await import(pathToFileURL(original))).Executor;
      const after = (await import(pathToFileURL(emitted))).Executor;
      for (const mode of ['early', 'normal', 'null', 'undefined', 'object']) for (const fault of faults) {
        const expected = await observe(before, initialize, receiver, mode, fault);
        const actual = await observe(after, initialize, receiver, mode, fault);
        assert.deepEqual(actual, expected, `${label} ${mode} ${fault}`);
      }
    }
  }
  await compareLiteralRoots();
  await compareAwaitedLiterals();
} finally {
  rmSync(directory, {recursive: true, force: true});
}
