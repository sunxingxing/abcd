import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [structure, compiler] = process.argv.slice(2);
const output = mkdtempSync(join(tmpdir(), 'abcd-generator-resume-join-'));
const choices = [
  ['nullish', 'return (probe.skip() ?? (yield probe.offer())) ? probe.yes() : probe.no();'],
  ['conditional', 'return (probe.flag ? probe.skip() : yield probe.offer()) ? probe.yes() : probe.no();'],
  ['catch', 'try { return probe.skip() ?? (yield probe.offer()); } catch (error) { return probe.caught(error); }'],
];

function observe(run, skip, flag, request, value, fail) {
  const events = [];
  const abrupt = new Error('original getter');
  const thrown = {injected: true};
  const step = (event, result) => {
    events.push(event);
    if (event === fail) throw abrupt;
    return result;
  };
  const probe = {
    flag,
    skip() { assert.equal(this, probe); return step('skip', skip); },
    offer() { assert.equal(this, probe); return step('offer', 'yielded'); },
    yes() { return step('yes', 'truthy'); },
    no() { return step('no', 'falsy'); },
    caught(error) { return step('catch', error === abrupt ? 'original' : error); },
  };
  const iterator = run(probe);
  assert.deepEqual(events, []);
  const call = (operation, argument) => {
    try { return iterator[operation](argument); }
    catch (error) {
      if (error === abrupt) return {error: 'original'};
      if (error === thrown) return {error: 'injected'};
      throw error;
    }
  };
  const results = [call('next', 'ignored'), call(request, request === 'throw' ? thrown : value),
    call('next', 'after completion')];
  return {results, events};
}

try {
  for (const [name, body] of choices) {
    const code = `export function* run(probe) { ${body} }`;
    const input = join(output, `${name}.js`);
    writeFileSync(input, code);
    const {run: original} = await import('data:text/javascript,' + encodeURIComponent(code));
    for (const optimization of [0, 2]) {
      const directory = join(output, `${name}-O${optimization}`);
      const abc = `${directory}.abc`;
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=18',
        `--opt-level=${optimization}`, `--output=${abc}`, input]);
      execFileSync(structure, [abc, directory, '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(directory, 'manifest.json')));
      const record = records.find(record => record.source_status !== 2);
      assert.ok(record?.source_complete, `${directory} ${JSON.stringify(record?.source_failure)}`);
      const {run} = await import(pathToFileURL(join(directory, record.source)));
      for (const skip of [null, undefined, false, 0, 'provided'])
        for (const flag of [false, true])
          for (const request of ['next', 'return', 'throw'])
            for (const value of [undefined, false, 17])
              for (const fail of [undefined, 'skip', 'offer', 'yes', 'no'])
                assert.deepEqual(observe(run, skip, flag, request, value, fail),
                  observe(original, skip, flag, request, value, fail),
                  `${name} O${optimization} ${skip} ${flag} ${request} ${value} ${fail}`);
    }
  }
} finally {
  rmSync(output, {recursive: true, force: true});
}
