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

try {
  for (const [name, receiver, observed] of [
    ['global', 'JSON', false], ['member', 'cfg.codecs', false], ['observed', 'cfg.codecs', true],
  ]) {
    const source = fixture(receiver, observed);
    const input = join(directory, `${name}.js`);
    writeFileSync(input, source);
    for (const api of [18, 24]) for (const opt of [0, 2]) {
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
} finally {
  rmSync(directory, {recursive: true, force: true});
}
