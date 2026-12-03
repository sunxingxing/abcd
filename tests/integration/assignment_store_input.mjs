import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, compiler, build] = process.argv.slice(2);
const directory = mkdtempSync(join(build, 'abcd-assignment-store-input-'));
const variants = [
  ['named', 'let value = target.field = make(); return [read];'],
  ['computed', 'let value = target[key()] = make(); return [read];'],
  ['cell', 'let inner; const readInner = () => inner; let value = inner = make(); return [read, readInner];'],
  ['selected', 'let value = target.field = flag ? make() : other(); return [read];'],
  ['short-circuit', 'let value = target.field = flag || make(); return [read];'],
  ['split-store', 'const saved = make(); target.field = saved; let value = saved; return [read];'],
  ['independent-read', 'const saved = make(); target.field = saved; let value = target.field; return [read];'],
  ['escaped', 'publish(read); let value = target.field = make(); return [read];'],
];

function observe(probe, flag, empty, fault) {
  const events = [], failure = {};
  const first = {kind: 'first'}, second = {kind: 'second'}, replacement = {kind: 'replacement'};
  let escaped;
  const step = (event, value) => {
    events.push(event);
    if (events.length === fault) throw failure;
    return value;
  };
  const inspect = value =>
    value === first ? 'first' : value === second ? 'second' : value === replacement ? 'replacement' : value;
  const read = callback => {
    try { return inspect(callback()); }
    catch (error) { assert.ok(error instanceof ReferenceError); return 'TDZ'; }
  };
  const target = {
    get field() { return step('getter', replacement); },
    set field(value) {
      assert.equal(this, target);
      step(['setter', inspect(value)]);
      if (escaped) step(['during setter', read(escaped)]);
      return replacement;
    },
  };
  const make = () => step('make', empty ? undefined : first);
  const other = () => step('other', second);
  const key = () => step('key', {[Symbol.toPrimitive]() { return step('convert key', 'field'); }});
  const publish = callback => { escaped = callback; step(['early', read(callback)]); };
  try {
    const result = probe(target, make, other, key, flag, publish).map(read);
    return {events, result};
  } catch (error) {
    assert.equal(error, failure);
    return {events, threw: true, late: escaped && read(escaped)};
  }
}

try {
  let count = 0;
  for (const [name, body] of variants) {
    const source = `export function probe(target, make, other, key, flag, publish) {
      const read = () => value;
      ${body}
    }`;
    const {probe: original} = await import('data:text/javascript,' + encodeURIComponent(source));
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
      assert.ok(row?.source_complete, `${name}/O${opt} ${JSON.stringify(row?.source_failure)}`);
      const {probe: actual} = await import(pathToFileURL(join(output, row.source)));
      for (const flag of [false, true]) for (const empty of [false, true]) {
        const successful = observe(original, flag, empty, 0);
        for (let fault = 0; fault <= successful.events.length; ++fault) {
          assert.deepEqual(observe(actual, flag, empty, fault), observe(original, flag, empty, fault),
            `${name}/O${opt}/${flag}/${empty}/${fault}`);
          ++count;
        }
      }
    }
  }
  console.log(`Assignment-result lexical stores: ${count} behavior comparisons passed`);
} finally {
  rmSync(directory, {recursive: true, force: true});
}
