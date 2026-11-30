import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, compiler, fixture] = process.argv.slice(2);
const directory = mkdtempSync(join(tmpdir(), 'abcd-class-self-outer-'));
const capturedLocalSource = `
export function factory(start, read) {
  let outer = start;
  class C {
    static {
      let local = C.read(2);
      C.getLocal = () => local;
      C.value = C.read(outer);
    }
    static read(value) { return read(value); }
    static refresh() { return ++outer; }
  }
  return C;
}`;
const classStoreSource = ['named', 'computed'].map(kind => `
export function ${kind}(host, initialize, key) {
  class C {
    static value = C.initialize();
    static initialize() { return initialize(C); }
  }
  ${kind === 'named' ? 'host.current' : 'host[key]'} = C;
}`).join('\n');

function observe({C, events, replace, factory}, shouldThrow) {
  const original = C.captured;
  const replacement = {id: 15};
  assert.equal(C.self, C);
  assert.equal(C.later(), original);
  replace(replacement);
  assert.equal(C.captured, original);
  assert.equal(C.later(), replacement);

  const trace = [], marker = {};
  const one = factory(replacement, error => {
    trace.push(error === marker ? 'original exception' : 'first call');
    if (shouldThrow && error === undefined) throw marker;
  });
  const two = factory(undefined, () => trace.push('second factory'));
  assert.equal(one.self, one);
  assert.equal(two.self, two);
  assert.notEqual(one, two);
  assert.equal(one.captured, replacement);
  assert.equal(two.captured, undefined);
  one.replace(original);
  assert.equal(one.later(), original);
  assert.equal(one.captured, replacement);
  assert.equal(two.later(), undefined);
  return {events, trace, original, replacement};
}

function observeCapturedLocal(factory, failAt) {
  const marker = {}, trace = [];
  const read = value => {
    trace.push(value);
    if (value === failAt) throw marker;
    return value * 3;
  };
  try {
    const first = factory(10, read);
    const second = factory(20, read);
    assert.notEqual(first, second);
    return {trace, values: [first.value, second.value, first.getLocal(), first.refresh(),
      first.getLocal(), first.refresh(), second.refresh(), second.getLocal()]};
  } catch (error) {
    assert.equal(error, marker);
    return {trace, threw: true};
  }
}

function observeClassStore(publish, failAt) {
  const marker = {}, value = {}, trace = [];
  let initializedClass;
  const host = {set current(klass) {
    assert.equal(this, host);
    assert.equal(klass, initializedClass);
    assert.equal(klass.value, value);
    trace.push('setter');
    if (failAt === 'setter') throw marker;
  }};
  const key = {[Symbol.toPrimitive]() {
    trace.push('key');
    if (failAt === 'key') throw marker;
    return 'current';
  }};
  const initialize = klass => {
    assert.equal(typeof klass, 'function');
    assert.equal(Object.hasOwn(klass, 'value'), false);
    initializedClass = klass;
    trace.push('initializer');
    if (failAt === 'initializer') throw marker;
    return value;
  };
  try {
    assert.equal(publish(host, initialize, key), undefined);
    return {trace};
  } catch (error) {
    assert.equal(error, marker);
    return {trace, threw: true};
  }
}

try {
  let compared = 0;
  const reference = readFileSync(fixture, 'utf8');
  for (const level of [0, 2]) {
    const output = join(directory, `O${level}`), abc = output + '.abc';
    execFileSync(compiler, ['--extension=ts', '--module', '--merge-abc', '--target-api-version=18',
      `--opt-level=${level}`, `--output=${abc}`, fixture]);
    execFileSync(engine, [abc, output, '--value-source']);
    const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
    const [record] = records.filter(row => row.source_status !== 2);
    assert.equal(record?.source_complete, true, JSON.stringify(record));
    const emitted = pathToFileURL(join(output, record.source));
    for (const shouldThrow of [false, true]) {
      const query = `#O${level}-throw-${shouldThrow}`;
      const expected = await import('data:text/javascript,' + encodeURIComponent(reference) + query);
      const actual = await import(emitted.href + query);
      assert.deepEqual(observe(actual, shouldThrow), observe(expected, shouldThrow));
      ++compared;
    }
  }
  const nameCollision = join(directory, 'captured-local.js');
  writeFileSync(nameCollision, capturedLocalSource);
  const oracle = await import('data:text/javascript,' + encodeURIComponent(capturedLocalSource));
  for (const level of [0, 2]) {
    const output = join(directory, `captured-local-O${level}`), abc = output + '.abc';
    execFileSync(compiler, ['--extension=js', '--module', '--merge-abc', '--target-api-version=18',
      `--opt-level=${level}`, `--output=${abc}`, nameCollision]);
    execFileSync(engine, [abc, output, '--value-source']);
    const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
    const [record] = records.filter(row => row.source_status !== 2);
    assert.equal(record?.source_complete, true, JSON.stringify(record));
    const actual = await import(pathToFileURL(join(output, record.source)).href);
    for (const failAt of [undefined, 2, 10, 20]) {
      assert.deepEqual(observeCapturedLocal(actual.factory, failAt), observeCapturedLocal(oracle.factory, failAt));
      ++compared;
    }
  }
  const classStoreFile = join(directory, 'class-store.js');
  writeFileSync(classStoreFile, classStoreSource);
  const classStoreOracle = await import('data:text/javascript,' + encodeURIComponent(classStoreSource));
  for (const level of [0, 2]) {
    const output = join(directory, `class-store-O${level}`), abc = output + '.abc';
    execFileSync(compiler, ['--extension=js', '--module', '--merge-abc', '--target-api-version=18',
      `--opt-level=${level}`, `--output=${abc}`, classStoreFile]);
    execFileSync(engine, [abc, output, '--value-source']);
    const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
    const [record] = records.filter(row => row.source_status !== 2);
    assert.equal(record?.source_complete, true, JSON.stringify(record));
    const actual = await import(pathToFileURL(join(output, record.source)).href);
    for (const kind of ['named', 'computed']) {
      for (const failAt of [undefined, 'initializer', 'key', 'setter']) {
        assert.deepEqual(observeClassStore(actual[kind], failAt), observeClassStore(classStoreOracle[kind], failAt));
        ++compared;
      }
    }
  }
  console.log(`${compared} phased outer capture comparisons`);
} finally { rmSync(directory, {recursive: true, force: true}); }
