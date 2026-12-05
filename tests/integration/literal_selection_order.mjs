import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const [engine, compiler, build] = process.argv.slice(2);
const directory = mkdtempSync(join(build, 'abcd-literal-selection-order-'));

const fields = `count: Number(state.element?.count) || 0, id: state.element?.id,
  essential: state.marker, title: state.choose() ? state.element?.left : state.element?.right`;
const fixtures = {
  buffered: `return {yes: !!state.element?.yes, ${fields},
    match: state.filter ? {...state.element, key: state.element?.suffix} : null, end: state.element?.end};`,
  doubleTruth: `return {yes: !!state.element?.yes ? true : false, ${fields}, end: state.element?.end};`,
};

function observe(run, available, chooseLeft, filter, fault) {
  const events = [];
  const failure = {};
  const event = (name, result) => {
    events.push(name);
    if (name === fault) throw failure;
    return result;
  };
  const element = {
    get yes() { return event('yes', available === 'truthy' ? 1 : 0); },
    get count() { return event('count', chooseLeft ? '7' : 'bad'); },
    get id() { return event('id', 19); },
    get left() { return event('left', 'a'); },
    get right() { return event('right', 'b'); },
    get suffix() { return event('suffix', 2); },
    get end() { return event('end', 5); },
  };
  const state = {
    get element() { return event('element', available === 'absent' ? null : element); },
    get marker() { return event('marker', true); },
    get filter() { return event('filter', filter); },
    choose() { assert.equal(this, state); return event('choose', chooseLeft); },
  };
  try {
    const result = run(state);
    return {events, result, keys: Object.keys(result)};
  } catch (error) {
    assert.equal(error, failure);
    return {events, thrown: true};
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
      const label = `${name}-O${opt}`;
      const output = join(directory, label);
      const abc = `${output}.abc`;
      execFileSync(compiler, ['--module', '--merge-abc', '--target-api-version=24', `--opt-level=${opt}`,
        `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      assert.ok(record?.source_complete, `${label} ${JSON.stringify(record?.source_failure)}`);
      const after = await load(readFileSync(join(output, record.source), 'utf8'));
      for (const available of ['absent', 'falsy', 'truthy']) {
        for (const chooseLeft of [false, true]) for (const filter of [false, true]) {
          for (const fault of ['', 'yes', 'count', 'choose', 'left', 'right', 'suffix', 'end']) {
            assert.deepEqual(observe(after, available, chooseLeft, filter, fault),
              observe(before, available, chooseLeft, filter, fault), `${label}/${available}/${chooseLeft}/${filter}/${fault}`);
          }
        }
      }
    }
  }
} finally {
  rmSync(directory, {recursive: true, force: true});
}
