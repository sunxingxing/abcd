import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, compiler] = process.argv.slice(2);
const predicate = `
  const value = target.read(arg, target.key);
  if (check.empty(value) || !value?.includes(target.needle)) return false;`;
const iteration = `
  for (const item of value.split('|')) if (check.equal(target.needle, item)) return true;
  return false;`;
const variants = {
  closure: `function run(arg) { ${predicate} ${iteration} }`,
  method: `class Runner { static run(arg) { ${predicate} ${iteration} } } const run = Runner.run;`,
  enumeration: `function run(arg) { ${predicate}
    for (const key in value) if (check.equal(target.needle, key)) return true;
    return false;
  }`,
  ternary: `function run(arg) {
    const value = target.read(arg, target.key);
    if (check.empty(value) || !(value == null ? undefined : value.includes(target.needle))) return false;
    ${iteration}
  }`,
  withoutLoop: `function run(arg) { ${predicate} return true; }`,
};

function observe(make, mode) {
  const events = [];
  const failure = new Error(mode);
  function record(event) {
    events.push(event);
    if (event === mode) throw failure;
  }
  const target = {
    get read() {
      assert.equal(this, target);
      record('read getter');
      return function (arg, key) {
        assert.equal(this, target);
        assert.equal(arg, 7);
        assert.equal(key, 'key');
        record('read call');
        return mode === 'null' ? null : value;
      };
    },
    get key() { record('key'); return 'key'; },
    get needle() { record('needle'); return 'match'; },
  };
  const iterator = {
    index: 0,
    next() {
      assert.equal(this, iterator);
      record('next');
      if (this.index++ === 0) return {value: 'other', done: false};
      return {value: 'match', done: mode === 'exhausted'};
    },
    get return() {
      record('close getter');
      return function () {
        assert.equal(this, iterator);
        record('close call');
        return {};
      };
    },
  };
  const value = {
    other: 1,
    match: 2,
    get includes() {
      record('includes getter');
      return function (needle) {
        assert.equal(this, value);
        assert.equal(needle, 'match');
        record('includes call');
        return mode !== 'miss';
      };
    },
    split(separator) {
      assert.equal(this, value);
      assert.equal(separator, '|');
      record('split');
      return {[Symbol.iterator]() { record('iterator'); return iterator; }};
    },
  };
  const check = {
    empty(input) {
      assert.equal(this, check);
      assert.equal(input, mode === 'null' ? null : value);
      record('empty');
      return mode === 'short circuit';
    },
    equal(left, right) {
      assert.equal(this, check);
      record('equal');
      return left === right;
    },
  };
  const run = make(target, check, early => assert.throws(() => early(7), ReferenceError));
  try {
    return {value: run(7), events};
  } catch (error) {
    assert.equal(error, failure);
    return {thrown: true, events};
  }
}

const scratch = mkdtempSync(join(tmpdir(), 'abcd-committed-selection-'));
let compared = 0;
try {
  for (const [name, implementation] of Object.entries(variants)) {
    const source = `export function make(initial, check, expose) {
      ${implementation}
      expose(run);
      const target = initial;
      return run;
    }`;
    const input = join(scratch, `${name}.js`);
    writeFileSync(input, source);
    const expected = await import('data:text/javascript,' + encodeURIComponent(source));
    for (const level of [0, 2]) {
      const out = join(scratch, `${name}-O${level}`);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=18',
        `--opt-level=${level}`, `--output=${out}.abc`, input]);
      execFileSync(engine, [`${out}.abc`, out, '--value-source']);
      const manifest = JSON.parse(readFileSync(join(out, 'manifest.json'), 'utf8'));
      const [record] = manifest.records.filter(item => item.source_status !== 2);
      assert.equal(record.source_complete, true, `${name}/O${level}: ${JSON.stringify(record.source_failure)}`);
      const actual = await import(pathToFileURL(join(out, record.source)));
      for (const mode of ['success', 'null', 'short circuit', 'miss', 'exhausted', 'read getter',
        'key', 'read call', 'empty', 'includes getter', 'needle', 'includes call', 'split',
        'next', 'equal', 'close getter', 'close call']) {
        assert.deepEqual(observe(actual.make, mode), observe(expected.make, mode), `${name}/O${level} ${mode}`);
        compared++;
      }
    }
  }
} finally {
  rmSync(scratch, {recursive: true, force: true});
}
console.log(`${compared} guarded call and committed selection behavior comparisons`);
