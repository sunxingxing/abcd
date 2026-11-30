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

const captureFactory = (control, publish = '', initializeBeforeGuard = false) => `
function spare() { return 0; }
export function setup(options) {
  function read(value) { return seen + current + value; }
  function write(value) { current = value; return options.convert(current + seen); }
  ${publish}
  const left = typeof options.start === 'function';
  const right = typeof options.finish === 'function';
  ${initializeBeforeGuard ? '' : control}
  let seen = 0;
  let current = options.seed();
  ${initializeBeforeGuard ? control : ''}
  return {read, write};
}`;
const fallback = 'return {read: spare, write: spare};';
const early = `if (!left && !right) ${fallback}`;
const scopeCases = {
  single: captureFactory(`if (!left) ${fallback}`),
  shared: captureFactory(early),
  reversed: captureFactory(`if (left || right) {} else ${fallback}`),
  consecutive: captureFactory(`if (!left) ${fallback} if (!right) ${fallback}`),
  escaped: captureFactory('if (!left && !right) return {read, write};', 'options.publish(read, write);'),
  throwing: captureFactory('if (!left && !right) throw options.stop();', 'options.publish(read, write);'),
  initialized: captureFactory(early, '', true),
  classBeforeGuard: `export function setup(options) {
    class Reader { read() { return value; } }
    if (!options.active()) return options.spare;
    let value = options.seed();
    return new Reader();
  }`,
};

function observeEarly(setup, left, right, fault) {
  const events = [];
  const marker = {};
  let captured;
  const event = value => {
    events.push(value);
    if (value === fault) throw marker;
  };
  const evaluate = (site, operation) => {
    try { events.push([site, operation()]); }
    catch (error) { events.push([site, error === marker ? 'marker' : error.name]); }
  };
  const exercise = (site, closure) => {
    if (closure?.read) evaluate(`${site}:read`, () => closure.read(1));
    if (closure?.write) evaluate(`${site}:write`, () => closure.write(4));
    if (closure?.read) evaluate(`${site}:reread`, () => closure.read(2));
  };
  try {
    const result = setup({
      get start() { event('start'); return left ? () => {} : false; },
      get finish() { event('finish'); return right ? () => {} : undefined; },
      active() { event('active'); return left; },
      spare: {read: () => 9},
      publish(read, write) { captured = {read, write}; exercise('publish', captured); event('publish'); },
      seed() { exercise('initializer', captured); event('seed'); return 3; },
      convert(value) { event('convert'); return value + 10; },
      stop() { event('stop'); return marker; },
    });
    exercise('result', result);
  } catch (error) { events.push(['setup', error === marker ? 'marker' : error.name]); }
  exercise('escaped', captured);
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
    execFileSync(engine, [abc, out, '--value-source', '--debug-artifacts']);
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
  let comparisons = 0;
  for (const [name, text] of Object.entries(scopeCases)) {
    const input = join(directory, name + '.js');
    writeFileSync(input, text);
    const {setup: original} = await import('data:text/javascript,' + encodeURIComponent(text));
    if (name === 'escaped') assert.ok(observeEarly(original, false, false).some(
      entry => Array.isArray(entry) && entry[0] === 'result:read' && entry[1] === 'ReferenceError'));
    for (const api of [17, 24]) for (const level of [0, 2]) {
      const label = `${name}-${api}-O${level}`;
      const output = join(directory, label), abc = output + '.abc';
      execFileSync(compiler, ['--extension=js', '--module', '--merge-abc', `--record-name=${name}`,
        `--target-api-version=${api}`, `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--debug-artifacts', '--value-source']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json')));
      const record = records.find(row => row.source_status !== 2);
      assert.equal(record?.source_complete, true, `${label}: ${JSON.stringify(record?.source_failure)}`);
      const {setup: emitted} = await import(pathToFileURL(join(output, record.source)));
      for (const left of [false, true]) for (const right of [false, true]) {
        for (const fault of [undefined, 'start', 'finish', 'active', 'publish', 'seed', 'convert', 'stop']) {
          assert.deepEqual(observeEarly(emitted, left, right, fault), observeEarly(original, left, right, fault),
            `${label}/${left}/${right}/${fault}`);
          ++comparisons;
        }
      }
    }
  }
  console.log(`${comparisons} early-exit capture and TDZ comparisons`);
} finally {
  rmSync(directory, {recursive: true, force: true});
}
