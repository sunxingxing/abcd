import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync} from 'node:fs';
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

try {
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
} finally { rmSync(directory, {recursive: true, force: true}); }
