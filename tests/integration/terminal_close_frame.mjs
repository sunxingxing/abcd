import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const [engine, compiler] = process.argv.slice(2);
const directory = mkdtempSync(join(process.cwd(), 'abcd-terminal-close-frame-'));
const load = text => import('data:text/javascript;base64,' + Buffer.from(text).toString('base64'));
const body = `
  for (const row of left) {
    const other = right.find(value => value.id === row.id);
    if (!other) return true;
    if (row.status !== other.status) return true;
  }
  return false;
`;
const source = `export class Subject { test(left, right) { ${body} } }`;
const observed = `export class Subject {
  test(left, right, observe) { try { ${body} } catch (error) { observe(error); throw error; } }
}`;

function exportRecord(name, text, api, level) {
  const input = join(directory, name + '.js');
  const out = join(directory, `${name}-${api}-O${level}`);
  writeFileSync(input, text);
  execFileSync(compiler, ['--module', '--merge-abc', `--target-api-version=${api}`,
    `--opt-level=${level}`, `--output=${out}.abc`, input]);
  execFileSync(engine, [`${out}.abc`, out, '--debug-artifacts', '--workers', '8']);
  const {records} = JSON.parse(readFileSync(join(out, 'manifest.json'), 'utf8'));
  const record = records.find(r => r.source_status !== 2);
  assert.ok(record);
  return {out, record};
}

function trace(Subject, mode, mismatch) {
  const events = [], bodyError = {}, closeError = {};
  const row = {id: 'match', status: 1};
  let visits = 0;
  const iterator = {
    next() {
      events.push('next');
      return visits++ ? {done: true} : {done: false, value: row};
    },
    get return() {
      events.push('get return');
      if (mode === 'getter' || mode === 'both') throw closeError;
      if (mode === 'absent') return null;
      if (mode === 'noncallable') return 2;
      return function () {
        assert.equal(this, iterator);
        events.push('call return');
        if (mode === 'call') throw closeError;
        return mode === 'primitive' ? 1 : {};
      };
    },
  };
  const left = {[Symbol.iterator]() { events.push('iterator'); return iterator; }};
  const right = {find(callback) {
    events.push('find');
    if (mode === 'body' || mode === 'both') throw bodyError;
    assert.equal(callback(row), true);
    assert.equal(callback({id: 'other'}), false);
    if (mode === 'exhausted') return row;
    return mismatch ? {status: 0} : undefined;
  }};
  try {
    return {result: new Subject().test(left, right), events};
  } catch (error) {
    return {error: error === bodyError ? 'body' : error === closeError ? 'close' : error.name, events};
  }
}

let comparisons = 0;
try {
  const original = (await load(source)).Subject;
  for (const api of [18, 24]) for (const level of [0, 2]) {
    const {out, record} = exportRecord('terminal', source, api, level);
    assert.equal(record.source_complete, true, JSON.stringify(record));
    assert.equal(record.source_conditional_bindings, undefined);
    const recovered = (await load(readFileSync(join(out, record.source), 'utf8'))).Subject;
    for (const mismatch of [false, true]) {
      for (const mode of ['exhausted', 'object', 'absent', 'noncallable', 'getter', 'call', 'primitive', 'body', 'both']) {
        assert.deepEqual(trace(recovered, mode, mismatch), trace(original, mode, mismatch), `${api} O${level} ${mode}`);
        ++comparisons;
      }
    }
    const counterexample = exportRecord('observer', observed, api, level).record;
    assert.equal(counterexample.source_complete, false, JSON.stringify(counterexample));
    assert.ok(counterexample.source_conditional_bindings?.length, JSON.stringify(counterexample));
  }
  console.log(`${comparisons} terminal-close behavior comparisons and four observer counterexamples`);
} finally {
  rmSync(directory, {recursive: true, force: true});
}
