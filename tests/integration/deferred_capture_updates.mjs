import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, compiler, fixture] = process.argv.slice(2);
const directory = mkdtempSync(join(tmpdir(), 'abcd-deferred-capture-updates-'));
const expected = await import('data:text/javascript,' + encodeURIComponent(readFileSync(fixture, 'utf8')));

function observe(create, choose, empty, failAt) {
  const events = [], marker = {};
  const initialValue = {level: 'initial value'};
  const laterValue = {level: 'later value'};
  let escaped;
  const publish = callback => {
    escaped = callback;
    read('early');
    if (failAt === 'publish') throw marker;
  };
  const read = timing => {
    try {
      const value = escaped();
      events.push([timing, value === initialValue ? 'initial object' : value === laterValue ? 'later object' : value]);
    } catch (error) {
      events.push([timing, error.name]);
    }
  };
  const initial = callback => {
    events.push('initial');
    if (callback) escaped = callback;
    if (escaped) read('during initial');
    if (failAt === 'initial') throw marker;
    return empty ? undefined : initialValue;
  };
  const update = () => {
    events.push('update');
    if (escaped) read('during update');
    if (failAt === 'update') throw marker;
    return laterValue;
  };
  try {
    escaped = create(choose, publish, initial, update);
  } catch (error) {
    events.push(['create threw', error === marker]);
  }
  if (escaped) read('late');
  return events;
}

try {
  let compared = 0;
  for (const level of [0, 2]) {
    const output = join(directory, `O${level}`), abc = output + '.abc';
    execFileSync(compiler, ['--extension=ts', '--module', '--merge-abc', '--target-api-version=18',
      `--opt-level=${level}`, `--output=${abc}`, fixture]);
    execFileSync(engine, [abc, output, '--value-source']);
    const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
    const [record] = records.filter(row => row.source_status !== 2);
    assert.equal(record?.source_complete, true, JSON.stringify(record));
    const actual = await import(pathToFileURL(join(output, record.source)));
    for (const name of ['make', 'initializeUndefined']) {
      for (const choose of [false, true]) for (const empty of [false, true]) {
        for (const failAt of [undefined, 'publish', 'initial', 'update']) {
          assert.deepEqual(observe(actual[name], choose, empty, failAt), observe(expected[name], choose, empty, failAt),
            `O${level}/${name}/${choose}/${empty}/${failAt}`);
          ++compared;
        }
      }
    }
  }
  console.log(`${compared} deferred capture update comparisons`);
} finally { rmSync(directory, {recursive: true, force: true}); }
