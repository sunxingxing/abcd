// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdirSync, mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join, relative} from 'node:path';
import {pathToFileURL} from 'node:url';

// The record root is a class method or a plain module function.
// usage: close_reentry_guard.mjs ENGINE ES2ABC [ARK_PREVIEWER_ORACLE]
// The third argument adds the DevEco previewer VM comparison of the original
// module and the recompiled published module.
const [structure, compiler, oracle] = process.argv.slice(2);

const prelude = `const TAG = 'llm';
function input(close) {
  return { [Symbol.iterator]() {
    let sent = false;
    return {
      next() { if (sent) return { done: true }; sent = true; return { value: 1, done: false }; },
      get return() { if (close === 'getter') throw issue; return function () { if (close === 'call') throw issue; return { done: true }; }; },
    };
  } };
}
`;
const body = `  let result = 'done';
  try {
    for (const item of items) {
      const read = () => item;
      try {
        if (mode === 'body') throw issue;
        if (mode === 'inside') return 'inside';
      } catch (error) {
        note(TAG, 'inner', error === issue);
        return 'caught';
      }
      if (mode === 'outside') return 'outside';
      if (mode === 'plain') throw issue;
    }
  } catch (error) {
    note(TAG, 'outer', error === issue);
    result = 'outer';
  }
  return result;
`;
// The record root is a class method or a plain module function.
const forms = [
  ['class', `${prelude}export class Client {\n  async run(items, mode) {\n${body}  }\n}\n`],
  ['function', `${prelude}export async function run(items, mode) {\n${body}}\n`],
];
const fixture = forms[0][1];

async function observe(Client, close, mode) {
  const events = [];
  const issue = {};
  globalThis.issue = issue;
  globalThis.note = (tag, where, same) => events.push([where, same, tag === 'llm' ? 'tag' : typeof tag]);
  const items = {[Symbol.iterator]() {
    let sent = false;
    return {
      next() { if (sent) return {done: true}; sent = true; return {value: 1, done: false}; },
      get return() {
        events.push(['close']);
        if (close === 'getter') throw issue;
        return function () { if (close === 'call') throw issue; return {done: true}; };
      },
    };
  }};
  try {
    events.push(['return', await new Client().run(items, mode)]);
  } catch (error) {
    events.push(['throw', error === issue ? 'issue' : error.name]);
  }
  return events;
}

const tag = 'tag', shared = 'function';
const inner = label => ['inner', true, label], outer = label => ['outer', true, label];
const close = ['close'];
const ark = {
  // A body failure reaches the catch with its iteration frame. The return of
  // that catch loses the frame, so the outer catch reads a shifted frame.
  'ok:body': [inner(tag), close, ['return', 'caught']],
  'ok:inside': [close, ['return', 'inside']],
  'ok:outside': [close, ['return', 'outside']],
  'ok:plain': [close, outer(tag), ['return', 'outer']],
  'getter:body': [inner(tag), close, outer(shared), ['return', 'outer']],
  // The failed close of the return inside the try re-enters the catch after
  // the return released the iteration frame. The closed flag keeps the
  // re-entered catch from closing again.
  'getter:inside': [close, inner(shared), ['return', 'caught']],
  'getter:outside': [close, outer(shared), ['return', 'outer']],
  'getter:plain': [close, outer(tag), ['return', 'outer']],
};
for (const key of ['body', 'inside', 'outside', 'plain']) ark[`call:${key}`] = ark[`getter:${key}`];
// A return has already left the try block of the loop body, so script
// semantics hand the failed close to the outer catch directly.
const script = {...ark, 'getter:inside': [close, outer(shared), ['return', 'outer']]};
script['call:inside'] = script['getter:inside'];
// The fixture itself always reads its module tag.
const original = Object.fromEntries(Object.entries(script).map(([key, events]) => [key,
  events.map(event => event[0] === 'inner' || event[0] === 'outer' ? [...event.slice(0, 2), tag] : event)]));
const scenarios = [];
for (const failure of ['ok', 'getter', 'call']) for (const mode of ['body', 'inside', 'outside', 'plain'])
  scenarios.push([`${failure}:${mode}`, failure, mode]);

const load = file => import(pathToFileURL(file).href);
const compile = (input, output, api, level, extension) => execFileSync(compiler, ['--module', '--merge-abc',
  `--extension=${extension}`, `--target-api-version=${api}`, `--opt-level=${level}`, `--output=${output}`, input]);
const conditional = /^\(frameClosed \? function\(\) \{ "use sendable"; \}\.constructor : local\d+\)$/;

async function nestedTrace(run, mode, failure) {
  const events = [], bodyError = {}, closeError = {}, cleanupError = {}, cell = {};
  const single = (name, value) => ({
    [Symbol.iterator]() {
      let sent = false;
      return {
        next() {
          if (sent) return {done: true};
          sent = true;
          return {done: false, value};
        },
        get return() {
          events.push(name);
          if (name === 'inner' && failure === 'getter') throw closeError;
          return () => {
            events.push(name + ' call');
            if (name === 'inner' && failure === 'call') throw closeError;
            return {done: true};
          };
        },
      };
    },
  });
  const act = () => {
    if (mode === 'body') throw bodyError;
    return mode !== 'exhaust';
  };
  act.end = () => {
    events.push('end');
    if (mode === 'cleanup') throw cleanupError;
  };
  try {
    const result = await run(single('outer', single('inner', cell)), act);
    assert.equal(result, mode === 'exhaust' ? undefined : cell);
    events.push('returned');
  } catch (error) {
    if (error === bodyError) events.push('body');
    else if (error === closeError) events.push('close');
    else if (error === cleanupError) events.push('cleanup');
    else throw error;
  }
  return events;
}

async function checkNested(directory, relay, level) {
  const loop = 'for (const cell of row) { if (await act(cell)) return cell; }';
  const inner = relay ? `try { ${loop} } catch (error) { throw error; }` : loop;
  const source = `export async function run(rows, act) {
    try { for (const row of rows) { ${inner} } } finally { act.end(); }
  }`;
  const output = join(directory, `nested-${relay}-O${level}`);
  writeFileSync(output + '.js', source);
  compile(output + '.js', output + '.abc', 18, level, 'js');
  execFileSync(structure, [output + '.abc', output, '--debug-artifacts', '--workers', '8'],
    {env: {...process.env, ABCD_DEBUG_ARTIFACTS: '1'}});
  const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
  const record = records.find(item => item.source_status !== 2);
  assert.equal(record.source_status, 0, JSON.stringify(record.source_failure));
  const evaluate = code => import('data:text/javascript,' + encodeURIComponent(code));
  const expected = await evaluate(source);
  const actual = await evaluate(readFileSync(join(output, record.source), 'utf8'));
  for (const mode of ['return', 'body', 'cleanup', 'exhaust']) {
    for (const failure of ['ok', 'getter', 'call']) {
      const trace = await nestedTrace(expected.run, mode, failure);
      // API 18 protects the inline cleanup on return. Its throw reaches
      // the cleanup handler again with both iterator guards already set.
      if (mode === 'cleanup' && failure === 'ok') trace.splice(-1, 0, 'end');
      assert.deepEqual(await nestedTrace(actual.run, mode, failure), trace, `${output} ${mode} ${failure}`);
    }
  }
}

const directory = mkdtempSync(join(tmpdir(), 'abcd-close-reentry-guard-'));
try {
  for (const relay of [false, true]) for (const level of [0, 1, 2]) await checkNested(directory, relay, level);
  writeFileSync(join(directory, 'fixture.mjs'), fixture);
  const {Client: Fixture} = await load(join(directory, 'fixture.mjs'));
  for (const [key, failure, mode] of scenarios)
    assert.deepEqual(await observe(Fixture, failure, mode), original[key], `fixture ${key}`);

  let published;
  for (const [form, text] of forms) for (const api of [18, 24]) for (const level of [0, 1, 2]) {
    const label = `${form}-API${api}-O${level}`;
    const input = join(directory, `fixture-${label}.js`), output = join(directory, label);
    const binary = output + '.abc';
    writeFileSync(input, text);
    compile(input, binary, api, level, 'js');
    execFileSync(structure, [binary, output, '--debug-artifacts', '--workers', '8'],
      {env: {...process.env, ABCD_DEBUG_ARTIFACTS: '1'}, stdio: ['ignore', 'ignore', 'pipe']});
    const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
    const records = manifest.records.filter(record => record.source_status !== 2);
    assert.equal(records.length, 1, label);
    const [record] = records;
    assert.equal(record.source_complete, true, `${label} ${JSON.stringify(record.source_failure)}`);
    assert.equal(record.source_language, 'arkts', label);
    assert.equal(record.source_conditional_bindings, undefined, label);
    assert.match(record.source, /\.ets$/, label);
    const file = join(output, record.source);
    const bytes = readFileSync(file);
    const printed = bytes.toString();
    assert.doesNotMatch(printed, /INCOMPLETE|UNRECOVERED/, label);
    const metadata = JSON.parse(readFileSync(join(output, record.metadata), 'utf8'));
    const method = metadata.methods.find(row => row.runtime_name === 'run').entity;
    const {positions} = JSON.parse(readFileSync(join(output, record.method_positions), 'utf8'));
    // Both tag reads, in the catch of the loop body and in the outer catch,
    // select the SharedFunction constructor at their original positions.
    const selected = new Set();
    for (const span of positions) {
      if (span.method !== method || span.origin_kind !== 'instruction') continue;
      const text = bytes.subarray(span.begin[0], span.end[0]).toString();
      if (conditional.test(text)) selected.add(`${span.begin}.${span.end}`);
    }
    assert.equal(selected.size, 2, label);
    assert.match(printed, /let frameClosed = false, closeValue;/, label);
    assert.match(printed, /frameClosed = true, closeValue\);/, label);
    if (form === 'class') {
      assert.match(printed, /note\(\(frameClosed \? function\(\) \{ "use sendable"; \}\.constructor : local0\), "inner"/, label);
      assert.match(printed, /note\(\(frameClosed \? function\(\) \{ "use sendable"; \}\.constructor : local0\), "outer"/, label);
    }

    const plain = output + '-plain';
    execFileSync(structure, [binary, plain, '--workers', '8'],
      {env: {...process.env, ABCD_DEBUG_ARTIFACTS: '0'}, stdio: ['ignore', 'ignore', 'pipe']});
    assert.deepEqual(readFileSync(join(plain, relative('sources', record.source))), bytes, label);

    const recovered = join(directory, `recovered-${label}.mjs`);
    writeFileSync(recovered, bytes);
    const module = await load(recovered);
    const Client = form === 'class' ? module.Client : class { run = module.run; };
    for (const [key, failure, mode] of scenarios)
      assert.deepEqual(await observe(Client, failure, mode), script[key], `${label} ${key}`);

    execFileSync(compiler, ['--module', '--merge-abc', '--extension=ts', `--target-api-version=${api}`,
      `--opt-level=${level}`, `--output=${output}-recompiled.abc`, file]);
    if (label === 'class-API24-O0') published = printed;
  }

  let compared = 0;
  if (oracle) {
    const native = join(directory, 'native');
    mkdirSync(native);
    const driver = join(native, 'driver.js');
    writeFileSync(driver, `
const Client = globalThis.abcdOracleConstructor;
const scenarios = ${JSON.stringify(scenarios)};
${observe.toString()}
(async () => {
  const trace = [];
  for (const [key, failure, mode] of scenarios) trace.push([key, ...(await observe(Client, failure, mode))]);
  globalThis.abcdOracleTrace = JSON.stringify(trace);
})();
`);
    const originalText = fixture.replace('export class Client {', 'export default class Client {');
    const recoveredText = published.replace('export { Client as Client };', 'export default Client;');
    assert.notEqual(recoveredText, published, 'default export of the published module');
    for (const [name, text, extension] of [['original', originalText, 'js'], ['recovered', recoveredText, 'ts']]) {
      const input = join(native, `${name}.${extension}`);
      writeFileSync(input, text);
      for (const level of [0, 1, 2]) compile(input, join(native, `${name}-O${level}.abc`), 24, level, extension);
    }
    for (const level of [0, 1, 2]) {
      execFileSync(compiler, ['--extension=js', '--target-api-version=24', `--opt-level=${level}`,
        `--output=${native}/driver-O${level}.abc`, driver]);
      for (const name of ['original', 'recovered']) {
        const log = execFileSync(oracle, [`${native}/driver-O${level}.abc`, `${native}/${name}-O${level}.abc`,
          `${name}-O${level}`], {encoding: 'utf8'});
        const line = log.split('\n').find(row => row.startsWith('ABCD-ARK-TRACE '));
        assert.ok(line, `${name} O${level}`);
        const trace = JSON.parse(line.slice('ABCD-ARK-TRACE '.length));
        assert.equal(trace.length, scenarios.length, `${name} O${level}`);
        for (const [index, [key]] of scenarios.entries()) {
          assert.equal(trace[index][0], key, `${name} O${level}`);
          // The original bytecode and the recompiled published source agree
          // on every close, read and result of the previewer VM.
          assert.deepEqual(trace[index].slice(1), ark[key], `${name} O${level} ${key}`);
          ++compared;
        }
      }
    }
  }
  console.log(JSON.stringify({configurations: forms.length * 4,
    scenarios: scenarios.length * forms.length * 4, arkScenarios: compared}));
} finally {
  rmSync(directory, {recursive: true, force: true});
}
