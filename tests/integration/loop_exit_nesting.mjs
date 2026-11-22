import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {copyFileSync, mkdtempSync, readFileSync, rmSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, compiler, fixture] = process.argv.slice(2);
const normal = {0: 3, 1: 4, 2: 1, 4: 2, 6: 1, 7: 2, 8: 2, 9: 2, 10: 2};
const limits = [
  normal, {...normal, 0: 0}, {...normal, 1: 0}, {...normal, 2: 4},
  {...normal, 3: 1}, {...normal, 5: 1}, {...normal, 6: 0}, {...normal, 14: 1},
  {0: 1, 1: 1},
];
const failureSites = ['', 'test:6', 'test:0', 'visit:4', 'visit:8', 'visit:12', 'visit:14', 'visit:16'];

async function observe(fn, allowance, failAt) {
  const counters = new Map();
  const events = [];
  const error = new RangeError('sentinel');
  function event(kind, site) {
    events.push([kind, site]);
    if (`${kind}:${site}` === failAt) throw error;
  }
  const test = site => {
    event('test', site);
    const count = counters.get(site) ?? 0;
    counters.set(site, count + 1);
    return count < (allowance[site] ?? 0);
  };
  const visit = site => {
    event('visit', site);
    return site * 100;
  };
  try {
    events.push(['return', await fn(test, visit)]);
  } catch (caught) {
    events.push(['throw', caught.name, caught === error]);
  }
  return events;
}

const directory = mkdtempSync(join(tmpdir(), 'abcd-loop-exit-nesting-'));
try {
  const source = join(directory, 'oracle.mjs');
  copyFileSync(fixture, source);
  const oracle = await import(pathToFileURL(source));
  let comparisons = 0;
  for (const level of [0, 2]) {
    const abc = join(directory, `O${level}.abc`);
    const output = join(directory, `O${level}`);
    execFileSync(compiler, ['--module', '--merge-abc', `--opt-level=${level}`, '--output', abc, fixture]);
    execFileSync(engine, [abc, output, '--value-source']);
    const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
    const [record] = records.filter(row => row.source_status !== 2);
    assert.equal(record?.source_complete, true, JSON.stringify(record));
    const actual = await import(pathToFileURL(join(output, record.source)));
    for (const name of Object.keys(oracle)) for (const allowance of limits) for (const failure of failureSites) {
      assert.deepEqual(await observe(actual[name], allowance, failure), await observe(oracle[name], allowance, failure),
        `O${level} ${name} ${JSON.stringify(allowance)} ${failure}`);
      ++comparisons;
    }
  }
  console.log(`${comparisons} loop nesting trace comparisons`);
} finally {
  rmSync(directory, {recursive: true, force: true});
}
