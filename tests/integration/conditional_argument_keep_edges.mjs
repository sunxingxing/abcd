import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const [engine, compiler, build] = process.argv.slice(2);
const directory = mkdtempSync(join(build, 'abcd-conditional-argument-keep-edges-'));
const arm = (name, convert) => `(state.${name}?.title || "") + ` +
  (convert ? `String(state.${name}?.index || 0)` : `(state.${name}?.index || 0)`);
const condition = convert => `state.first ? ${arm('first', convert)} : ${arm('second', convert)}`;
const fixtures = {
  direct: `Text.create(${condition(true)});`,
  captured: `return mode => { Text.create(${condition(true)}); if (mode) Text.width(10); };`,
  withoutConversion: `Text.create(${condition(false)});`,
};

function observe(run, captured, selected, mode, fault) {
  const events = [];
  const failure = {};
  const event = (name, result) => {
    events.push(name);
    if (name === fault) throw failure;
    return result;
  };
  let replacement = false;
  const text = {
    get create() {
      event('lookup');
      const name = replacement ? 'replacement' : 'create';
      return function (value) { assert.equal(this, text); event(name); events.push(value); };
    },
    width(size) { assert.equal(this, text); event('width'); events.push(size); },
  };
  const object = {
    get title() { return event('title', mode === 'empty' ? '' : `${selected}:`); },
    get index() {
      return event('index', mode === 'empty' ? 0 : {
        [Symbol.toPrimitive](hint) { return event(`coerce ${hint}`, 7); },
      });
    },
  };
  const reads = {first: 0, second: 0};
  const read = name => {
    replacement = true;
    const count = ++reads[name];
    const available = name === selected && (mode !== 'changes' || count !== 2);
    return event(`${name} ${count}`, available ? object : null);
  };
  const state = {get first() { return read('first'); }, get second() { return read('second'); }};
  const previous = Object.getOwnPropertyDescriptor(globalThis, 'Text');
  Object.defineProperty(globalThis, 'Text', {value: text, configurable: true});
  try {
    const result = run(state);
    if (captured) result(mode !== 'empty');
    return {events};
  } catch (error) {
    assert.equal(error, failure);
    return {events, thrown: true};
  } finally {
    if (previous) Object.defineProperty(globalThis, 'Text', previous);
    else delete globalThis.Text;
  }
}

const load = async text => (await import(`data:text/javascript,${encodeURIComponent(text)}`)).run;

try {
  for (const [name, body] of Object.entries(fixtures)) {
    const text = `export function run(state) { ${body} }`;
    const before = await load(text);
    const input = join(directory, `${name}.mjs`);
    writeFileSync(input, text);
    for (const opt of [0, 2]) {
      const label = `${name}-O${opt}`, output = join(directory, label), abc = `${output}.abc`;
      execFileSync(compiler, ['--module', '--merge-abc', '--target-api-version=24', `--opt-level=${opt}`,
        `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      assert.ok(record?.source_complete, `${label} ${JSON.stringify(record?.source_failure)}`);
      const after = await load(readFileSync(join(output, record.source), 'utf8'));
      for (const selected of ['first', 'second']) for (const mode of ['full', 'empty', 'changes']) {
        for (const fault of ['', 'lookup', 'first 1', 'second 1', 'title', 'index',
          'coerce string', 'coerce default', 'create', 'width']) {
          assert.deepEqual(observe(after, name === 'captured', selected, mode, fault),
            observe(before, name === 'captured', selected, mode, fault), `${label}/${selected}/${mode}/${fault}`);
        }
      }
    }
  }
} finally {
  rmSync(directory, {recursive: true, force: true});
}
