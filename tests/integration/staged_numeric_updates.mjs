import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, compiler] = process.argv.slice(2);
const directory = mkdtempSync(join(tmpdir(), 'abcd-staged-numeric-updates-'));

async function observe(run, name, size, fault, catchFault) {
  const events = [];
  const error = new Error(fault);
  const catchError = new Error('catch');
  const values = {
    *[Symbol.iterator]() {
      try {
        for (let index = 0; index < size; index++) {
          events.push(['step', index]);
          yield index;
        }
      } finally {
        events.push(['close']);
      }
    },
  };
  const input = {
    prepare(item) {
      assert.equal(this, input);
      events.push(['prepare', item]);
      if (name === 'inner') return fault === `prepare:${item}` ? Promise.reject(error) : Promise.resolve();
      if (fault === `prepare:${item}`) throw error;
    },
    check(item) {
      assert.equal(this, input);
      events.push(['check', item]);
      if (fault === `check:${item}`) throw error;
    },
    caught(thrown, failures) {
      assert.equal(this, input);
      assert.equal(thrown, error);
      events.push(['caught', failures]);
      if (catchFault) throw catchError;
    },
  };
  try {
    const awaited = name === 'inner' ? values : fault === 'await' ? Promise.reject(error) : Promise.resolve(values);
    return {value: await run(awaited, input), events};
  } catch (thrown) {
    assert.ok(thrown === error || thrown === catchError);
    return {thrown: thrown === error ? fault : 'catch', events};
  }
}

try {
  let comparisons = 0;
  for (const name of ['outer', 'inner', 'dec']) {
    const source = `export async function run(values, input) {
      let x = 0, y = 0;
      ${name === 'inner' ? '' : 'const items = await values;'}
      for (const item of ${name === 'inner' ? 'values' : 'items'}) {
        try {
          ${name === 'inner' ? 'await ' : ''}input.prepare(item);
          ${name === 'dec' ? '--x' : 'x++'};
          input.check(item);
        } catch (error) {
          y++;
          input.caught(error, y);
        }
      }
      return [x, y];
    }`;
    const original = (await import(`data:text/javascript,${encodeURIComponent(source)}`)).run;
    const input = join(directory, `${name}.js`);
    writeFileSync(input, source);
    for (const api of [12, 24]) for (const level of [0, 2]) {
      const label = `${name}-API${api}-O${level}`;
      const output = join(directory, label);
      const abc = `${output}.abc`;
      execFileSync(compiler, ['--module', '--merge-abc', `--target-api-version=${api}`,
        `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const row = records.find(record => record.source_status !== 2);
      assert.ok(row?.source_complete, `${label} ${JSON.stringify(row?.source_failure)}`);
      const recovered = (await import(pathToFileURL(join(output, row.source)))).run;
      for (const size of [0, 1, 3]) for (const catchFault of [false, true]) {
        for (const fault of ['', 'await', 'prepare:0', 'check:0', 'prepare:1', 'check:1']) {
          assert.deepEqual(await observe(recovered, name, size, fault, catchFault),
            await observe(original, name, size, fault, catchFault), `${label} ${size} ${fault} ${catchFault}`);
          comparisons++;
        }
      }
    }
  }
  console.log(`Staged numeric updates: ${comparisons} behavior comparisons passed`);
} finally {
  rmSync(directory, {recursive: true, force: true});
}
