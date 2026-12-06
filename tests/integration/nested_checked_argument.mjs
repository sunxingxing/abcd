import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const [engine, compiler] = process.argv.slice(2);
const directory = mkdtempSync(join(process.cwd(), 'abcd-nested-checked-argument-'));
const cases = {
  nested: 'outer.run(take ? choices.a : choices.b, literal, checked.make(left, right))',
  middle: 'outer.run(take ? choices.a : choices.b, middle(), checked.make(left, right))',
  double: 'outer.run(take ? choices.a : choices.b, literal, checked.make(checked.make(left, right), right))',
  both: 'checked.emit(take ? choices.a : choices.b, literal, another.make(left, right))',
  direct: 'outer.run(take ? choices.a : choices.b, literal, checked)',
  reversed: 'outer.run(checked.make(left, right), literal, take ? choices.a : choices.b)',
};
const load = async source => (await import(`data:text/javascript,${encodeURIComponent(source)}`)).factory;

function observe(factory, name, take, ready, fault, replace) {
  const events = [];
  const marker = {};
  const event = (label, value) => {
    events.push(label);
    if (label === fault) throw marker;
    return value;
  };
  const outer = {};
  const checked = {};
  const another = {};
  const receiver = name === 'both' ? checked : outer;
  const member = name === 'both' ? 'emit' : 'run';
  Object.defineProperty(receiver, member, {configurable: true, get() {
    return event('outer get', function(first, second, third) {
      assert.equal(this, receiver);
      return event('outer call', [first, second, third === checked ? 'checked' : third]);
    });
  }});
  for (const owner of [checked, another]) Object.defineProperty(owner, 'make', {get() {
    return event('inner get', function(left, right) {
      assert.equal(this, owner);
      return event('inner call', `${left}:${right}`);
    });
  }});
  const choices = {};
  for (const side of ['a', 'b']) Object.defineProperty(choices, side, {get() {
    if (replace) Object.defineProperty(receiver, member, {value() { return event('replacement'); }});
    return event(`choice ${side}`, side);
  }});
  const caught = error => {
    assert.ok(error === marker || error instanceof ReferenceError, String(error));
    return event(error === marker ? 'caught injected error' : 'caught TDZ', null);
  };
  const run = factory(outer, take, choices, 'literal', 'left', 'right',
    () => event('middle', 'middle'), checked, another, ready, caught);
  return {value: run(), events};
}

try {
  let comparisons = 0;
  for (const [name, expression] of Object.entries(cases)) {
    const source = `export function factory(outer, take, choices, literal, left, right, middle, value, other, ready, caught) {
      function run() { try { return ${expression}; } catch (error) { return caught(error); } }
      if (!ready) return run;
      let checked = value;
      let another = other;
      return run;
    }`;
    const input = join(directory, `${name}.js`);
    writeFileSync(input, source);
    const original = await load(source);
    if (name === 'middle') {
      assert.deepEqual(observe(original, name, true, false, undefined, true).events,
        ['outer get', 'choice a', 'middle', 'caught TDZ']);
      assert.deepEqual(observe(original, name, false, true, undefined, true).events,
        ['outer get', 'choice b', 'middle', 'inner get', 'inner call', 'outer call']);
    }
    for (const opt of [0, 2]) {
      const output = join(directory, `${name}-O${opt}`);
      const abc = `${output}.abc`;
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=18',
        `--record-name=${name}`, `--opt-level=${opt}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--debug-artifacts', '--workers', '8']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const row = records.find(record => record.planned_source?.endsWith(`/${name}.mjs`));
      assert.ok(row?.source_complete, `${name}/O${opt}: ${JSON.stringify(row?.source_failure)}`);
      const recovered = await load(readFileSync(join(output, row.source), 'utf8'));
      const faults = [undefined, 'outer get', 'choice a', 'choice b', 'middle', 'inner get', 'inner call', 'outer call'];
      for (const take of [false, true]) for (const ready of [false, true]) {
        for (const fault of faults) for (const replace of [false, true]) {
          const args = [name, take, ready, fault, replace];
          assert.deepEqual(observe(recovered, ...args), observe(original, ...args), JSON.stringify([opt, ...args]));
          ++comparisons;
        }
      }
    }
  }
  console.log(`${comparisons} checked argument comparisons`);
} finally {
  rmSync(directory, {recursive: true, force: true});
}
