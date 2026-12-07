import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, compiler, build] = process.argv.slice(2);
const directory = mkdtempSync(join(build, 'abcd-phased-phi-argument-catch-'));
const variants = [
  ['call', 'return map.set(key, flag || check() === 2);'],
  ['coercion', 'return map.set(key, flag || -operand === 2);'],
  ['two-calls', 'return map.set(key, flag || check() === other());'],
  ['conditional', 'return map.set(key, flag ? check() === 2 : other() === 3);'],
  ['conditional-store', 'return map.set(key, map.item ? map.item : (map.item = check()));'],
  ['store-before-argument', 'return map.set(key, flag ? (map.item = check()) : other(), other());'],
  ['and', 'return map.set(key, flag && check() === 2);'],
  ['loop', 'while (advance()) { map.set(key, flag || check() === 2); }'],
  ['changed-catch-state', 'return map.set(key, flag || check() === (saved = other()));', false],
];

function observe(run, flag, number, fault) {
  const events = [];
  const failure = {};
  const saved = {};
  const nextSaved = {};
  const step = (name, value) => {
    events.push(name);
    if (events.length === fault) throw failure;
    return value;
  };
  let replaced = false;
  let itemReads = 0;
  const map = {
    get set() {
      const lookup = replaced ? 'replacement lookup' : 'original lookup';
      return step(lookup, function (key, enabled) {
        assert.equal(this, map);
        return step([lookup, key, enabled], enabled);
      });
    },
    get item() { return step('read item', flag ? ++itemReads : 0); },
    set item(value) { replaced = true; step(['write item', value]); },
  };
  const check = () => { replaced = true; return step('check', number); };
  const other = () => { replaced = true; return step('other', number === 2 ? nextSaved : 3); };
  const open = () => step('open', saved);
  const onError = (error, value) => {
    assert.equal(error, failure);
    events.push(['catch', value === saved ? 'first' : value === nextSaved ? 'second' : value]);
    return 'caught';
  };
  const operand = {[Symbol.toPrimitive]() { replaced = true; return step('convert', -number); }};
  let turns = 0;
  const advance = () => step('advance', turns++ < 2);
  return {value: run(map, 'key', flag, check, other, open, onError, operand, advance), events};
}

try {
  let count = 0;
  for (const [name, body, complete = true] of variants) {
    const source = `export function run(map, key, flag, check, other, open, onError, operand, advance) {
      let saved;
      try { saved = open(); ${body} } catch (error) { return onError(error, saved); }
    }`;
    const {run: original} = await import('data:text/javascript,' + encodeURIComponent(source));
    const input = join(directory, name + '.js');
    writeFileSync(input, source);
    for (const opt of [0, 2]) {
      const output = join(directory, `${name}-O${opt}`);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=24',
        `--opt-level=${opt}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const row = records.find(record => record.source_status !== 2);
      const label = `${name}/O${opt}`;
      if (!complete && !row?.source_complete) {
        // Distinct catch inputs need their own save points. A later proof
        // can recover this case if it preserves the behavior checked below.
        assert.equal(row?.source_status, 3, label);
        assert.ok(row?.source_failure?.call_reference, label);
        continue;
      }
      assert.ok(row?.source_complete, `${label} ${JSON.stringify(row?.source_failure)}`);
      const {run: actual} = await import(pathToFileURL(join(output, row.source)));
      for (const flag of [false, true]) for (const number of [2, 3]) {
        const successful = observe(original, flag, number, 0);
        for (let fault = 0; fault <= successful.events.length; ++fault) {
          assert.deepEqual(observe(actual, flag, number, fault), observe(original, flag, number, fault),
            `${label}/${flag}/${number}/${fault}`);
          ++count;
        }
      }
    }
  }
  console.log(`Phased Phi argument catches: ${count} behavior comparisons passed`);
} finally {
  rmSync(directory, {recursive: true, force: true});
}
