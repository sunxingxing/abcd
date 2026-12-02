import assert from 'node:assert/strict';
import { execFileSync } from 'node:child_process';
import { mkdtempSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { join } from 'node:path';

const [engine, compiler, build] = process.argv.slice(2);
const argumentsText = `item.column ?? zero, item.row ?? zero,
  (item.column ?? zero) + item.area[zero], (item.row ?? zero) + item.area[one]`;
const invoke = `grids[item.page].markGridForRect(new RectItem(${argumentsText}), Status.OCCUPIED);`;
const late = `const saved = new RectItem(${argumentsText});
  grids[item.page].markGridForRect(saved, Status.OCCUPIED);`;
const variants = {
  caught: `const item = input; try { ${invoke} } catch (e) { grids.fail(e); }`,
  loop: `for (const item of input) { ${invoke} }`,
  conditional: `for (const item of input) { if (item.enabled) { ${invoke} } }`,
  late: `for (const item of input) { ${late} }`,
  plain: `const item = input; ${invoke}`,
};
const source = code => `export function run(grids, input, RectItem, Status) {
  let zero = 0, one = 1;
  ${code}
}`;
const load = async code => (await import('data:text/javascript;base64,' + Buffer.from(code).toString('base64'))).run;

function trace(run, loop, enabled, left, replace, failAt) {
  const events = [];
  const thrown = {};
  const event = (site, value) => {
    events.push(site);
    if (events.length === failAt) throw thrown;
    return value;
  };
  let constructors = 0, column = 0, row = 0, area = 0, changed = false;
  const grid = { get markGridForRect() {
    const method = changed ? 'replacement' : 'original';
    return event(`read ${method}`, function (rect, status) {
      assert.equal(this, grid);
      event(`call ${method}`);
      assert.equal(status, constructors);
      events.push(rect.args);
    });
  }};
  const grids = {
    get 0() { return event('read grid', grid); },
    fail(error) { assert.equal(error, thrown); event('catch'); },
  };
  const item = {
    get enabled() { return event('enabled', enabled); },
    get page() { return event('page', 0); },
    get column() { return event(`column ${++column}`, column === 1 ? left : 3); },
    get row() { return event(`row ${++row}`, row === 1 ? 0 : undefined); },
    get area() {
      return event(`area ${++area}`, { get 0() { return event('width', 11); }, get 1() { return event('height', 13); } });
    },
  };
  function RectItem(...args) {
    assert.equal(new.target, RectItem);
    event('construct');
    ++constructors;
    this.args = args;
    if (replace) changed = true;
  }
  let fed = false;
  const items = { [Symbol.iterator]() {
    event('iterator');
    return {
      next() { if (fed) return event('exhaust', { done: true }); fed = true; return event('next', { value: item }); },
      return() { return event('close', {}); },
    };
  }};
  try { run(grids, loop ? items : item, RectItem, { get OCCUPIED() { return event('status', constructors); } }); }
  catch (error) { assert.equal(error, thrown); events.push('throws'); }
  return events;
}

const dir = mkdtempSync(join(build, 'phased-eager-argument-'));
try {
  let comparisons = 0;
  for (const [name, body] of Object.entries(variants)) {
    const code = source(body);
    const original = await load(code);
    const loop = name !== 'plain' && name !== 'caught';
    const file = join(dir, `${name}.js`);
    writeFileSync(file, code);
    for (const api of [18, 24]) for (const level of [0, 2]) {
      const output = join(dir, `${name}-${api}-O${level}`);
      const abc = `${output}.abc`;
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', `--target-api-version=${api}`,
        `--opt-level=${level}`, `--output=${abc}`, file]);
      execFileSync(engine, [abc, output, '--debug-artifacts', '--workers', '8']);
      const records = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8')).records.filter(row => row.source_status !== 2);
      assert.equal(records.length, 1);
      const [record] = records;
      assert.ok(record.source_complete, `${name}/${api}/O${level}: ${JSON.stringify(record.source_failure)}`);
      const restored = await load(readFileSync(join(output, record.source), 'utf8'));
      for (const enabled of [false, true]) for (const left of [null, undefined, 0, 4]) for (const replace of [false, true]) {
        const normal = trace(original, loop, enabled, left, replace, 0);
        for (let at = 0; at <= normal.length; ++at) {
          assert.deepEqual(trace(restored, loop, enabled, left, replace, at), trace(original, loop, enabled, left, replace, at));
          ++comparisons;
        }
      }
    }
  }
  const earlyRead = await load(source(variants.loop));
  const lateRead = await load(source(variants.late));
  assert.notDeepEqual(trace(earlyRead, true, true, 0, true, 0), trace(lateRead, true, true, 0, true, 0));
  console.log(JSON.stringify({ comparisons }));
} finally {
  rmSync(dir, { recursive: true, force: true });
}
