import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {dirname, join} from 'node:path';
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

function observeNested(run, bind, bindCode, present, fault) {
  const events = [];
  const marker = new Error('marker');
  const step = event => { events.push(event); if (event === fault) throw marker; };
  const outer = {}, encoder = {};
  function member(owner, name, call) {
    Object.defineProperty(owner, name, {configurable: true, get() {
      step(`get ${name}`);
      return function (...args) {
        assert.equal(this, owner);
        step(name);
        return call(...args);
      };
    }});
  }
  member(outer, 'send', value => value);
  member(outer, 'wrap', value => ({wrapped: value}));
  member(encoder, 'map', value => value ?? 'empty');
  member(encoder, 'encode', (...args) => args);
  bind(outer, {
    get initial() { step('initial'); return 13; },
    get key() { step('key'); return 'send'; },
  }, encoder);
  bindCode({get kind() { step('code'); return 7; }});
  const input = {
    get first() {
      step('first');
      if (fault === 'replace') {
        Object.defineProperty(outer, 'send', {value() { step('replacement send'); }});
        Object.defineProperty(encoder, 'encode', {value() { step('replacement encode'); }});
      }
      return present ? {get leaf() { step('leaf'); return 'leaf'; }} : null;
    },
    get second() {
      step('second');
      return present ? {get kind() {
        step('kind');
        return {[Symbol.toPrimitive]() { step('coerce'); return 7; }};
      }} : undefined;
    },
  };
  try { return {events, result: JSON.stringify(run(input))}; }
  catch (error) { if (error !== marker) throw error; return {events, error: 'marker'}; }
}

async function checkNestedReferences() {
  const dependency = 'export let outer, defaults, encoder; export function bind(o, d, e) { outer = o; defaults = d; encoder = e; }';
  const codes = 'export let code; export function bindCode(value) { code = value; }';
  const compile = (source, binary, api, level) => execFileSync(compiler, ['--module', '--merge-abc', '--extension=ts',
    `--target-api-version=${api}`, ...(api === 12 ? ['--target-api-sub-version=beta3'] : []),
    `--opt-level=${level}`, `--output=${binary}`, source]);
  async function evaluate(text, file) {
    const dep = join(dirname(file), 'nested-dependency.mjs');
    const code = join(dirname(file), 'nested-codes.mjs');
    writeFileSync(dep, dependency);
    writeFileSync(code, codes);
    // Node validates Reference and argument semantics. The SDK roundtrip
    // below checks the original lazy import surface independently.
    writeFileSync(file, text.replaceAll('import lazy ', 'import '));
    const {bind} = await import(pathToFileURL(dep));
    const {bindCode} = await import(pathToFileURL(code));
    const {run} = await import(pathToFileURL(file));
    return (present, fault) => observeNested(run, bind, bindCode, present, fault);
  }
  const value = `encoder.encode(encoder.map(state.first?.leaf), 'type', state.second?.kind == code.kind)`;
  const variants = [
    ['lazy', true, `outer.send({initial: defaults.initial, value: ${value}})`],
    ['eager', false, `outer.send({initial: defaults.initial, value: ${value}})`],
    ['computed', true, `outer[defaults.key]({initial: defaults.initial, value: ${value}})`],
    ['three', true, `outer.wrap({wrapped: outer.send({initial: defaults.initial, value: ${value}})})`],
    ['array', true, `outer.send([defaults.initial, ${value}])`],
  ];
  for (const [name, lazy, expression] of variants) {
    const source = join(root, `nested-${name}.ts`);
    const original = `import ${lazy ? 'lazy ' : ''}{outer, defaults, encoder} from './nested-dependency.mjs';
import {code} from './nested-codes.mjs';
export function run(state) { return ${expression}; }`;
    writeFileSync(source, original);
    const expected = await evaluate(original, join(root, `nested-${name}.mjs`));
    for (const api of [12, 18]) for (const level of [0, 2]) {
      const label = `nested-${name}-${api}-O${level}`;
      const output = join(root, label), abc = `${output}.abc`;
      compile(source, abc, api, level);
      execFileSync(structure, [abc, output, '--value-source']);
      const record = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8')).records
        .find(entry => entry.source_status !== 2);
      assert.ok(record?.source_complete, `${label} ${JSON.stringify(record?.source_failure)}`);
      const text = readFileSync(join(output, record.source), 'utf8');
      assert.equal(text.includes('import lazy '), lazy);
      const actual = await evaluate(text, join(output, 'execution.mjs'));
      const recovered = join(output, 'recompile.ts');
      writeFileSync(recovered, text.replace(/\bas "run"(?=\s*})/g, 'as run'));
      compile(recovered, `${output}-again.abc`, api, level);
      for (const present of [false, true])
        for (const fault of [undefined, 'key', 'get send', 'initial', 'get encode', 'get map', 'first', 'leaf',
          'map', 'second', 'kind', 'code', 'coerce', 'encode', 'send', 'wrap', 'replace'])
          assert.deepEqual(actual(present, fault), expected(present, fault), `${label} ${present} ${fault}`);
    }
  }
}

try {
  await checkNestedReferences();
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
