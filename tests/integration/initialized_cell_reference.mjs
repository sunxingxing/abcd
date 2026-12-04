import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, compiler] = process.argv.slice(2);
const root = mkdtempSync(join(tmpdir(), 'abcd-initialized-cell-reference-'));
const body = `try {
    return data?.head.combine(data?.head.get('a') + tail, data?.head.get('b'));
  } catch (error) {
    return note(error);
  }`;
const binding = `let data = value;
  keep(() => data);`;
const variants = {
  local: `${binding}\n  ${body}`,
  incoming: `${binding}\n  return () => { ${body} };`,
  tdz: `function update() { ${body} }
  if (early) return update();
  let data = value;
  return update();`,
};

function observe(run, incoming, absent, failAt) {
  const events = [];
  const fault = new Error('sentinel');
  const step = (name, value) => {
    events.push(name);
    if (name === failAt) throw fault;
    return value;
  };
  const head = {
    get combine() {
      return step('combine-get', function (a, b) {
        assert.equal(this, head);
        return step('combine-call', [a, b]);
      });
    },
    get get() {
      Object.defineProperty(head, 'combine', {configurable: true,
        value() { throw new Error('used the replacement combine'); }});
      return step('get-method', function (key) {
        assert.equal(this, head);
        return step(`get-${key}`, key);
      });
    },
  };
  const value = absent ? null : {get head() { return step('head', head); }};
  const tail = {[Symbol.toPrimitive]() { return step('tail', ' suffix'); }};
  let read;
  const note = error => {
    assert.equal(error, fault);
    events.push('catch');
    return 'caught';
  };
  let result = run(value, tail, null, callback => { read = callback; }, note, false);
  if (incoming) result = result();
  assert.equal(read(), value);
  return {result, events};
}

try {
  for (const [name, contents] of Object.entries(variants)) {
    const input = join(root, `${name}.mjs`);
    writeFileSync(input, `export function run(value, tail, sink, keep, note, early) {\n  ${contents}\n}\n`);
    const {run: original} = await import(pathToFileURL(input));
    if (name === 'tdz') {
      const failure = original(null, '', null, null, error => error, true);
      assert.ok(failure instanceof ReferenceError);
    }
    for (const opt of [0, 2]) {
      const out = join(root, `${name}-O${opt}`);
      const abc = `${out}.abc`;
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=14',
        `--opt-level=${opt}`, `--record-name=${name}`, `--source-file=${name}.js`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, out, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(out, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      if (name === 'tdz' && !record?.source_complete) {
        const route = record?.source_failure?.call_reference;
        assert.equal(record?.source_status, 3, JSON.stringify(record));
        assert.ok(Number.isInteger(route?.checked?.guard_pc), JSON.stringify(record));
        continue;
      }
      assert.equal(record?.source_status, 0, `${name} O${opt} ${JSON.stringify(record)}`);
      const {run} = await import(pathToFileURL(join(out, record.source)));
      if (name === 'tdz') {
        const failure = run(null, '', null, null, error => error, true);
        assert.ok(failure instanceof ReferenceError);
        continue;
      }
      for (const absent of [false, true]) for (const failure of [null, 'head', 'combine-get',
        'get-method', 'get-a', 'tail', 'get-b', 'combine-call']) {
        assert.deepEqual(observe(run, name === 'incoming', absent, failure),
          observe(original, name === 'incoming', absent, failure), `${name} O${opt}, fault=${failure}`);
      }
    }
  }
} finally {
  rmSync(root, {recursive: true, force: true});
}
