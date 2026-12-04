import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, compiler, build] = process.argv.slice(2);
const work = mkdtempSync(join(build, 'abcd-mixed-catch-saves-'));
const forms = [
  {name: 'object', value: 'first()', nested: false},
  {name: 'array', value: '[first(), first()]', nested: true},
  {name: 'spread', value: '[...first()]', nested: true},
];

function observe(run, nested, failure, closeFailure) {
  const initial = {}, committed = {};
  const primary = new Error(failure), closing = new Error(closeFailure);
  const events = [];
  function event(name, value) {
    events.push(name);
    if (name === failure) throw primary;
    if (name === closeFailure) throw closing;
    return value;
  }
  function iterable(name, items) {
    return {[Symbol.iterator]() {
      event(`${name}:acquire`);
      let index = 0;
      const iterator = {
        get next() {
          return event(`${name}:next-get`, function () {
            assert.equal(this, iterator);
            const i = index++;
            event(`${name}:next:${i}`);
            return {
              get done() { return event(`${name}:done:${i}`, i >= items.length); },
              get value() { return event(`${name}:value:${i}`, items[i]); },
            };
          });
        },
        get return() {
          return event(`${name}:return-get`, function () {
            assert.equal(this, iterator);
            return event(`${name}:close`, {});
          });
        },
      };
      return iterator;
    }};
  }
  const target = {get field() {
    return event('field-get', function ({first}, saved) {
      assert.equal(this, target);
      assert.ok(first);
      assert.equal(saved, committed);
      event('field-call');
    });
  }};
  const inner = iterable('inner', [2, 3, 7]);
  const items = nested ? iterable('outer', [inner, iterable('second', [4])]) : inner;
  const [error, saved, carried] = run(() => initial, target, () => event('first', [1]),
    () => event('make', committed), items, (before, value) => event(`visit:${value}`, before + value));
  assert.ok(error === null || error === primary || error === closing, String(error));
  assert.ok(saved === initial || saved === committed);
  return {events, error: error === primary ? 'primary' : error === closing ? 'closing' : 'none',
    committed: saved === committed, carried};
}

try {
  for (const {name, value, nested} of forms) {
    const body = `for (const value of ${nested ? 'group' : 'items'}) {
      carried = visit(carried, value);
      if (carried === 5) break;
    }`;
    const input = join(work, `${name}.mjs`);
    writeFileSync(input, `export function run(init, target, first, make, items, visit) {
      let saved = init();
      let carried = 0;
      try {
        target.field({first: ${value}}, saved = make());
        ${nested ? `for (const group of items) { ${body} }` : body}
      } catch (error) { return [error, saved, carried]; }
      return [null, saved, carried];
    }`);
    const {run: original} = await import(pathToFileURL(input));
    for (const level of [0, 2]) {
      const out = join(work, `${name}-O${level}`);
      const abc = `${out}.abc`;
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=24',
        `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, out, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(out, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      assert.ok(record?.source_complete, `${name} O${level}: ${JSON.stringify(record?.source_failure)}`);
      const {run} = await import(pathToFileURL(join(out, record.source)));
      for (const fail of ['', 'field-get', 'first', 'make', 'field-call', 'outer:next:1', 'inner:acquire',
        'inner:next-get', 'inner:next:0', 'inner:next:1', 'inner:done:1', 'inner:value:1', 'visit:2', 'visit:3']) {
        for (const close of ['', 'inner:return-get', 'inner:close', 'outer:close']) {
          assert.deepEqual(observe(run, nested, fail, close), observe(original, nested, fail, close),
            `${name} O${level} ${fail} ${close}`);
        }
      }
    }
  }
} finally {
  rmSync(work, {recursive: true, force: true});
}
