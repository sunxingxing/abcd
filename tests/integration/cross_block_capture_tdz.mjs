import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {copyFileSync, mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, compiler] = process.argv.slice(2);
const directory = mkdtempSync(join(tmpdir(), 'abcd-cross-block-tdz-'));
const source = `
export function define(flag, log, publish, init, update) {
  if (flag) log('left'); else log('right');
  const read = () => late.value;
  const change = value => { late = value; };
  const wait = async token => { await token; return late.value; };
  publish(read, change, wait);
  let late = init();
  if (update) late = {value: 3};
  return read;
}`;

async function observe(define, flag, fault, update) {
  const events = [];
  const abort = Error('fault');
  const log = value => {
    events.push(value);
    if (fault === 'branch') throw abort;
  };
  function record(action) {
    try { events.push(action()); }
    catch (error) { events.push(error === abort ? 'abort' : error.name); }
  }
  let retained;
  let suspended;
  const publish = (read, change, wait) => {
    events.push('publish');
    retained = [read, change];
    record(read);
    record(() => change({value: 1}));
    suspended = wait(Promise.resolve()).then(
      value => events.push(['resume', value]),
      error => events.push(['resume', error.name]));
    if (fault === 'publish') throw abort;
  };
  const init = () => {
    events.push('init');
    if (fault === 'init') throw abort;
    return {get value() { events.push('get'); return 2; }};
  };
  record(() => define(flag, log, publish, init, update)());
  await suspended;
  if (retained) {
    record(retained[0]);
    record(() => retained[1]({value: 4}));
    record(retained[0]);
  }
  return events;
}

try {
  const input = join(directory, 'input.js');
  const reference = join(directory, 'reference.mjs');
  writeFileSync(input, source);
  writeFileSync(reference, source);
  const expected = (await import(pathToFileURL(reference))).define;
  for (const level of [0, 2]) {
    const out = join(directory, 'O' + level);
    const abc = out + '.abc';
    execFileSync(compiler, ['--extension=js', '--module', '--merge-abc', '--target-api-version=18',
      '--opt-level=' + level, '--output=' + abc, input]);
    execFileSync(engine, [abc, out, '--value-source']);
    const {records} = JSON.parse(readFileSync(join(out, 'manifest.json')));
    const record = records.find(row => row.source_status !== 2);
    assert.equal(record?.source_complete, true, JSON.stringify(record?.source_failure));
    const emitted = out + '.mjs';
    copyFileSync(join(out, record.source), emitted);
    const actual = (await import(pathToFileURL(emitted))).define;
    let cases = 0;
    for (const flag of [false, true]) {
      for (const fault of [undefined, 'branch', 'publish', 'init']) {
        for (const update of [false, true]) {
          assert.deepEqual(await observe(actual, flag, fault, update),
            await observe(expected, flag, fault, update), `O${level}/${flag}/${fault}/${update}`);
          ++cases;
        }
      }
    }
    console.log(`O${level}: ${cases} capture and TDZ comparisons`);
  }
} finally {
  rmSync(directory, {recursive: true, force: true});
}
