import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const [engine, compiler] = process.argv.slice(2);
const asModule = text => import('data:text/javascript;base64,' + Buffer.from(text).toString('base64'));
const selected = '[input.field, ...(list?.map(x => x.id) ?? [])]';
const bare = '[input.field, ...list.map(x => x.id)]';
const cases = {
  nested: [`return target.consume([tag, ${selected}]);`, [2], true],
  distinct: [`return target.consume([flag ? input.other : tag, ${selected}]);`, [2], true],
  flat: [`return target.consume(${selected});`, [2], true],
  separate: [`const inner = ${selected}; return target.consume([tag, inner]);`, [2], true],
  unconditional: [`return target.consume([tag, ${bare}]);`, [0, 2], false],
};

function fixture(body) {
  return `export function run(target, tag, input, list, fail, flag) {
    try { ${body} } catch (error) { return fail(error); }
  }`;
}

function observe(run, state, flag, failure) {
  const events = [], marker = {};
  const event = (name, value) => {
    events.push(name);
    if (failure === name) throw marker;
    return value;
  };
  const value = {get id() { return event('id read', 19); }};
  const iterable = {[Symbol.iterator]() {
    event('iterator acquisition');
    let done = false;
    return {next() {
      event('iterator step');
      if (done) return {done: true};
      done = true;
      return {get done() { return event('done read', false); },
        get value() { return event('value read', 19); }};
    }};
  }};
  const list = {get map() {
    event('map lookup');
    return function (callback) {
      assert.equal(this, list);
      event('map call');
      assert.equal(callback(value), 19);
      return state === 'empty result' ? null : iterable;
    };
  }};
  const target = {get consume() {
    return event('callee lookup', function (result) {
      assert.equal(this, target);
      return event('callee call', result);
    });
  }};
  const input = {
    get field() {
      Object.defineProperty(target, 'consume', {value() { return event('replacement'); }});
      return event('inner field', 11);
    },
    get other() { return event('outer selection', 13); },
  };
  const result = run(target, 7, input, state === 'absent' ? null : list,
    error => event('catch', error), flag);
  if (events.includes('catch')) assert.equal(result, marker);
  return {events, result: result === marker ? 'caught' : result};
}

const directory = mkdtempSync(join(process.cwd(), 'abcd-phased-nested-array-'));
let compared = 0;
try {
  const {run: nested} = await asModule(fixture(cases.nested[0]));
  const {run: separate} = await asModule(fixture(cases.separate[0]));
  assert.notDeepEqual(observe(nested, 'present', true), observe(separate, 'present', true));
  for (const [name, [body, options, canSkip]] of Object.entries(cases)) {
    const text = fixture(body);
    const {run: original} = await asModule(text);
    const input = join(directory, `${name}.js`);
    writeFileSync(input, text);
    for (const opt of options) {
      const output = join(directory, `${name}-O${opt}`);
      execFileSync(compiler, ['--module', '--merge-abc', `--opt-level=${opt}`, `--output=${output}.abc`, input]);
      execFileSync(engine, [`${output}.abc`, output, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      assert.ok(record?.source_complete, `${name} O${opt}: ${JSON.stringify(record?.source_failure)}`);
      const {run: recovered} = await asModule(readFileSync(join(output, record.source)));
      for (const state of canSkip ? ['present', 'absent', 'empty result'] : ['present']) {
        for (const flag of [true, false]) {
          const {events} = observe(original, state, flag);
          for (const failure of new Set([undefined, ...events])) {
            assert.deepEqual(observe(recovered, state, flag, failure), observe(original, state, flag, failure),
              `${name} O${opt} ${state} ${flag} ${failure}`);
            ++compared;
          }
        }
      }
    }
  }
  console.log(`${compared} nested array selection behavior comparisons`);
} finally {
  rmSync(directory, {recursive: true, force: true});
}
