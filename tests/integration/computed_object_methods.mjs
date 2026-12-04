import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const [structure, compiler, buildDirectory] = process.argv.slice(2);
const directory = mkdtempSync(join(buildDirectory, 'computed-object-methods-'));
const load = source => import('data:text/javascript,' + encodeURIComponent(source));
function recover(label, source, level) {
  const input = join(directory, `${label}.js`);
  const bytecode = join(directory, `${label}.abc`);
  const output = join(directory, label);
  writeFileSync(input, source);
  execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=18',
    `--opt-level=${level}`, `--output=${bytecode}`, input]);
  execFileSync(structure, [bytecode, output, '--debug-artifacts', '--workers', '8']);
  const rows = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8')).records;
  const record = rows.find(row => row.source_status !== 2);
  return {record, source: record.source && readFileSync(join(output, record.source), 'utf8')};
}

const source = `
export function build(parts) {
  try {
    return {head: parts.head(), [parts.key()]() { return this.head; }, tail: parts.tail()};
  } catch (error) {
    parts.caught(error);
    return null;
  }
}
export function early(parts) {
  try {
    const key = parts.key;
    return {head: parts.head(), [key]() { return this.head; }, tail: parts.tail()};
  } catch (error) {
    parts.caught(error);
    return null;
  }
}
export class Buffered {
  static build() {
    const saved = Symbol.iterator;
    return {next: () => true, [saved]() { return this; }};
  }
}`;
const superMethod = `export function build(key) { return {[key]() { return super.answer; }}; }`;
const marker = {};
const symbol = Symbol('key');
function effects(build, key, failure, early = false) {
  const trace = [];
  let live = key;
  const parts = {
    head() { trace.push('head'); if (early) live = 'changed'; return 17; },
    tail() { trace.push('tail'); return 29; },
    caught(value) { trace.push(value === marker ? 'caught' : 'different exception'); },
  };
  const read = () => {
    trace.push('key');
    const captured = live;
    return {[Symbol.toPrimitive](hint) {
      trace.push(['coerce', hint]);
      if (failure) throw marker;
      return captured;
    }};
  };
  if (early) Object.defineProperty(parts, 'key', {get: read});
  else parts.key = read;
  const output = build(parts);
  if (!output) return {trace, output};
  const properties = Reflect.ownKeys(output).map(key => {
    const {value, writable, configurable, enumerable} = Object.getOwnPropertyDescriptor(output, key);
    const result = typeof value === 'function' ? [value.name, value.call({head: 37})] : value;
    return [key, result, writable, configurable, enumerable];
  });
  return {trace, properties, ordinaryPrototype: Object.getPrototypeOf(output) === Object.prototype};
}

try {
  const expected = await load(source);
  for (const level of [0, 2]) {
    const restored = recover(`methods-O${level}`, source, level);
    assert.equal(restored.record.source_status, 0, JSON.stringify(restored.record.source_failure));
    const actual = await load(restored.source);
    for (const key of ['extra', 'head', 'tail', '', '__proto__', symbol]) {
      for (const failure of [false, true]) {
        assert.deepEqual(effects(actual.build, key, failure), effects(expected.build, key, failure),
          `${level}/${String(key)}/${failure}`);
        assert.deepEqual(effects(actual.early, key, failure, true), effects(expected.early, key, failure, true),
          `${level}/${String(key)}/${failure}/early`);
      }
    }
    const iterator = actual.Buffered.build();
    assert.strictEqual(iterator[Symbol.iterator](), iterator);
    assert.equal(iterator.next(), true);
    assert.throws(() => new iterator[Symbol.iterator](), TypeError);
    assert.deepEqual(Reflect.ownKeys(iterator), ['next', Symbol.iterator]);
    assert.notEqual(recover(`super-O${level}`, superMethod, level).record.source_status, 0);
  }
} finally {
  rmSync(directory, {recursive: true, force: true});
}
