import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [structure, compiler] = process.argv.slice(2);
const root = mkdtempSync(join(tmpdir(), 'abcd-later-literal-'));
const choice = 'model.select ? model.left : model.right';
const nested = '[["key", value]]';
const cases = [
  {name: 'optional', args: `route, model.item?.read(), ${nested}`},
  {name: 'coalesce', args: `route, model.read() ?? "", ${nested}`},
  {name: 'constructor', args: `route, ${choice}, new model.Ctor(${nested})`},
  {name: 'object', args: `route, ${choice}, {entry:{key:value}, more:model.late()}`, caught: true},
  {name: 'spread', args: `route, ${choice}, [["key", value], ...model.later]`},
  {name: 'siblings', args: `route, ${choice}, [value, model.late()], [model.end]`},
  {name: 'earlier', args: `[value, model.late()], ${choice}, route`},
  {name: 'optional-coalesce', args: `route, model.item?.read() ?? "", new Map(${nested})`, levels: [2]},
  {name: 'later-selection', args: 'model.first?.width, model.second?.height == 0'},
  {name: 'later-selection-caught', args: 'model.first?.width, model.second?.height == 0', caught: true},
  {name: 'later-selections-computed', args: 'model.first?.width, model.second?.[model.key] == 0, model.third?.width !== value, model.end'},
];

async function observe(run, present, select, fault) {
  const marker = new Error('original');
  const events = [];
  const step = event => {
    events.push(event);
    if (event === fault) throw marker;
  };
  const api = {};
  Object.defineProperty(api, 'nav', {configurable: true, get() {
    step('callee');
    return function (...args) {
      assert.equal(this, api);
      step('call');
      return {then(resolve, reject) {
        events.push('await');
        if (fault === 'reject') reject(marker);
        else resolve(args.map(value => value instanceof Map ? [...value] : value));
      }};
    };
  }});
  const read = function () {
    assert.equal(this, model);
    step('read');
    return select ? null : 'read value';
  };
  const model = {
    get item() { step('item'); return present ? model : undefined; },
    get first() { step('first base'); return present ? model : undefined; },
    get second() {
      step('second base');
      if (fault === 'replace') Object.defineProperty(api, 'nav', {value() { step('replacement'); }});
      return select ? model : undefined;
    },
    get third() { step('third base'); return present || select ? model : undefined; },
    get key() { step('key'); return 'height'; },
    get width() { step('width'); return 17; },
    get height() {
      step('height');
      return {[Symbol.toPrimitive]() { step('coerce'); return 0; }};
    },
    read,
    get select() { step('select'); return select; },
    get left() { step('left'); return 'left value'; },
    get right() { step('right'); return 'right value'; },
    get Ctor() {
      step('get ctor');
      return class { constructor(rows) { step('construct'); this.rows = rows; } };
    },
    late() {
      step('later');
      if (fault === 'replace') Object.defineProperty(api, 'nav', {value() { step('replacement'); }});
      return 'later value';
    },
    get later() {
      step('spread source');
      return {[Symbol.iterator]() { step('iterator'); return [3, 4][Symbol.iterator](); }};
    },
    get end() { step('end'); return 'last value'; },
    report(error) { step('catch'); return error === marker ? 'caught original' : error.name; },
  };
  try {
    const result = await run(api, model, 'route value', 17);
    return {events, result: JSON.stringify(result)};
  } catch (error) {
    if (error !== marker) throw error;
    return {events, error: 'original'};
  }
}

try {
  for (const {name, args, caught, levels = [0, 2]} of cases) {
    const input = join(root, `${name}.js`);
    const body = `return await api.nav(${args});`;
    const code = `export async function run(api, model, route, value) {
      ${caught ? `try { ${body} } catch (error) { return model.report(error); }` : body}
    }`;
    writeFileSync(input, code);
    const {run: original} = await import('data:text/javascript,' + encodeURIComponent(code));
    for (const api of [12, 18]) for (const level of levels) {
      const label = `${name}-${api}-O${level}`;
      const output = join(root, label);
      const abc = `${output}.abc`;
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js',
        `--target-api-version=${api}`, `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(structure, [abc, output, '--value-source']);
      const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = manifest.records.find(entry => entry.source_status !== 2);
      assert.ok(record?.source_complete, `${label} ${JSON.stringify(record?.source_failure)}`);
      const {run} = await import(pathToFileURL(join(output, record.source)));
      for (const present of [false, true]) for (const select of [false, true])
        for (const fault of [undefined, 'callee', 'item', 'read', 'select', 'left', 'right', 'get ctor',
          'construct', 'later', 'replace', 'spread source', 'iterator', 'end', 'call', 'reject',
          'first base', 'second base', 'third base', 'key', 'width', 'height', 'coerce'])
          assert.deepEqual(await observe(run, present, select, fault),
            await observe(original, present, select, fault), `${label} ${present} ${select} ${fault}`);
    }
  }
} finally {
  rmSync(root, {recursive: true, force: true});
}
