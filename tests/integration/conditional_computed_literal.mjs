import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const [structure, compiler, disassemble, buildDirectory] = process.argv.slice(2);
const root = mkdtempSync(join(buildDirectory, 'abcd-computed-literal-'));
const cases = [
  ['conditional-value', '[keys.reason]: input.reason ? input.left : input.right'],
  ['caught-conditional-value', '[keys.reason]: input.reason ? input.left : input.right', true],
  ['conditional-key', '[input.reason ? keys.reason : keys.backup]: input.right'],
  ['conditional-key-and-value', '[input.reason ? keys.reason : keys.backup]: input.reason ? input.left : input.right'],
  ['logical-value', '[keys.reason]: input.reason || input.right'],
  ['optional-value', '[keys.reason]: input.reason?.value'],
  ['nullish-value', '[keys.reason]: input.reason ?? input.right'],
  ['joint-computed-value', "['subRecId']: data?.subRecId ?? fallback", false, true],
  ['joint-computed-key', '[keys?.subRecId ?? fallback]: data.item', false, true],
];
const marker = {};
const symbol = Symbol('field');
const asModule = source => import('data:text/javascript,' + encodeURIComponent(source));

function observe(select, failure, reason, labels, joint) {
  const events = [];
  function read(object, values) {
    return new Proxy(values, {get(target, key) {
      const event = `${object}.${key}`;
      events.push(event);
      if (event === failure) throw marker;
      return target[key];
    }});
  }
  try {
    const result = joint
      ? select(read('input', {ident: reason, parent: 2, subRecId: reason, item: 7, nested: null}),
        read('keys', {...labels, subRecId: labels.reason}), read('helper', {
          zero: 0, prior() {}, identity(value) { return value; }, defaultCategory: 'fallback',
        }))
      : select(read('keys', labels), read('input', {code: 1, reason, left: 2, right: 3}));
    if (result === marker) return {events, caught: true};
    assert.equal(Object.getPrototypeOf(result), Object.prototype);
    return {events, entries: Reflect.ownKeys(result).map(key => [key, result[key]])};
  } catch (error) {
    assert.equal(error, marker);
    return {events, threw: true};
  }
}

function compile(input, output, api, opt, extension) {
  execFileSync(compiler, ['--module', '--merge-abc', `--extension=${extension}`,
    `--target-api-version=${api}`, `--opt-level=${opt}`, `--output=${output}`, input]);
}

function computedDefinitions(abc) {
  const assembly = abc + '.pa';
  execFileSync(disassemble, [abc, assembly]);
  const source = readFileSync(assembly, 'utf8');
  return (source.match(/^\s+callruntime\.definefieldbyvalue /gm) ?? []).length;
}

async function checkUnbufferedFields() {
  const variants = [
    ['joint-field', `return {[fields.v0]: row.v0,
      [fields.selected]: row.deep?.[hint] ?? fallback, [fields.end]: row.end};`, 3],
    ['optional-field', `return {[fields.v0]: row.v0,
      [fields.selected]: row.deep?.[hint], [fields.end]: row.end};`, 3],
    ['escaped-set', `const saved = {}; row.expose(saved);
      saved[fields.selected] = row.deep?.[hint] ?? fallback; return saved;`, 0],
  ];
  const assigned = Symbol('assigned value');
  const run = (select, failure, value, names, missing) => {
    const events = [];
    const mark = (name, value) => {
      events.push(name);
      if (name === failure) throw marker;
      return value;
    };
    const fields = {
      get v0() { return mark('key first', names.first); },
      get selected() { return mark('key selected', names.selected); },
      get end() { return mark('key end', names.end); },
    };
    let exposed;
    const row = {
      prepare() { assert.equal(this, row); mark('prepare'); },
      get v0() { return mark('value first', false); },
      get deep() { return mark('receiver', value === undefined ? undefined : {
        get [symbol]() { return mark('lookup', value); },
      }); },
      get end() { return mark('value end', 4); },
      expose(target) {
        assert.equal(this, row);
        mark('expose');
        exposed = target;
        const prototype = {};
        Object.defineProperty(prototype, names.selected, { set(value) {
          assert.equal(this, exposed);
          mark('setter');
          Object.defineProperty(this, assigned, { value });
        }});
        Object.setPrototypeOf(exposed, prototype);
      },
    };
    try {
      const result = select(fields, missing ? null : row, symbol, undefined, 7, undefined);
      if (exposed) assert.equal(result, exposed);
      else assert.equal(Object.getPrototypeOf(result), Object.prototype);
      return { events, entries: Reflect.ownKeys(result).map(key => [key, Object.getOwnPropertyDescriptor(result, key)]) };
    } catch (error) {
      assert.equal(error, marker);
      return { events, threw: true };
    }
  };
  let comparisons = 0;
  for (const [name, body, definitions] of variants) {
    const source = `export function select(fields, row, hint, tag, fallback, other) {
      if (!row) return {};
      row.prepare();
      ${body}
    }`;
    const { select: original } = await asModule(source);
    const input = join(root, `${name}.js`);
    writeFileSync(input, source);
    for (const api of [18, 24]) for (const opt of [0, 2]) {
      const output = join(root, `${name}-API${api}-O${opt}`);
      const abc = `${output}.abc`;
      compile(input, abc, api, opt, 'js');
      assert.equal(computedDefinitions(abc), definitions);
      execFileSync(structure, [abc, output, '--workers', '8', '--debug-artifacts']);
      const records = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8')).records.filter(r => r.source_status !== 2);
      assert.equal(records.length, 1);
      const [record] = records;
      assert.ok(record.source_complete, `${name}/API${api}/O${opt}: ${JSON.stringify(record.source_failure)}`);
      const { select: restored } = await asModule(readFileSync(join(output, record.source), 'utf8'));
      for (const value of [undefined, null, false, 0, 5]) for (const names of [
        { first: '__proto__', selected: symbol, end: 'end' },
        { first: 'same', selected: 'same', end: 'same' },
      ]) {
        for (const failure of [null, 'prepare', 'key first', 'value first', 'key selected', 'receiver',
          'lookup', 'key end', 'value end', 'expose', 'setter']) {
          assert.deepEqual(run(restored, failure, value, names, false), run(original, failure, value, names, false));
          ++comparisons;
        }
      }
      assert.deepEqual(run(restored, null, 0, {}, true), run(original, null, 0, {}, true));
      ++comparisons;
    }
  }
  return comparisons;
}

async function checkDeferredObservations() {
  const fields = '["first"]: a || "", ["last"]: b || ""';
  const variants = [
    ['later-getter', `const value = {${fields}}; return sink.report(value);`, 2],
    ['two-observations', `const value = {${fields}}; sink.report(value); return sink.report(value);`, 2],
    ['nested-later-getter', `const value = {["nested"]: {${fields}}, marker: 7}; return sink.report(value);`, 3],
    ['dynamic-later-getter', 'const value = {[keys.first]: input.a || input.fallback, [keys.last]: input.b || input.fallback}; return sink.report(value);', 2],
    ['early-getter', `return sink.report({${fields}});`, 2],
  ];
  function run(select, failure, a, b, names) {
    const events = [];
    const event = name => {
      events.push(name);
      if (name === failure) throw marker;
    };
    const watch = (owner, values) => new Proxy(values, {get(target, key) {
      event(`${owner}.${key}`);
      return target[key];
    }});
    let seen;
    const sink = {get report() {
      event('sink.read');
      return function (value) {
        assert.equal(this, sink);
        if (seen) assert.equal(value, seen);
        seen = value;
        event('sink.call');
        return value;
      };
    }};
    const show = value => {
      if (value === null || typeof value !== 'object') return value;
      assert.equal(Object.getPrototypeOf(value), Object.prototype);
      return Reflect.ownKeys(value).map(key => {
        const field = Object.getOwnPropertyDescriptor(value, key);
        return [key, field.enumerable, field.configurable, field.writable, show(field.value)];
      });
    };
    try {
      return {events, result: show(select(watch('key', names),
        watch('input', {a, b, fallback: 9}), sink))};
    } catch (error) {
      assert.equal(error, marker);
      return {events, threw: true};
    }
  }
  let comparisons = 0;
  for (const [name, body, definitions] of variants) {
    const source = `export function select(keys, input, sink) {
      const a = input.a, b = input.b;
      ${body}
    }`;
    const {select: original} = await asModule(source);
    const input = join(root, name + '.js');
    writeFileSync(input, source);
    for (const api of [12, 18]) for (const opt of [0, 2]) {
      const output = join(root, `${name}-API${api}-O${opt}`);
      const abc = output + '.abc';
      compile(input, abc, api, opt, 'js');
      assert.equal(computedDefinitions(abc), definitions);
      execFileSync(structure, [abc, output, '--value-source', '--workers', '8', '--debug-artifacts']);
      const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = manifest.records.find(item => item.source_status !== 2);
      assert.ok(record?.source_complete, `${name}/API${api}/O${opt}: ${JSON.stringify(record?.source_failure)}`);
      const {select: restored} = await asModule(readFileSync(join(output, record.source), 'utf8'));
      for (const a of [null, false, 0, 'a']) for (const b of [undefined, '', 'b']) {
        for (const names of [{first: '__proto__', last: symbol}, {first: 'same', last: 'same'}]) {
          for (const failure of [null, 'input.a', 'input.b', 'input.fallback', 'key.first', 'key.last', 'sink.read', 'sink.call']) {
            assert.deepEqual(run(restored, failure, a, b, names), run(original, failure, a, b, names),
              `${name}/API${api}/O${opt}/${failure}`);
            comparisons++;
          }
        }
      }
    }
  }
  return comparisons;
}

try {
  let comparisons = await checkUnbufferedFields();
  for (const [name, field, caught, joint] of cases) {
    const body = `return {[keys.code]: input.code, ${field}};`;
    const source = joint ? `export function select(data, keys, helper) {
      const fallback = helper.zero;
      helper.prior(fallback);
      return {['ident']: data?.ident ?? '', ['parent']: helper.identity(data?.parent),
        ${field}, ['category']: data?.nested?.category ?? helper.defaultCategory};
    }` : `export function select(keys, input) {
      ${caught ? `try { ${body} } catch (error) { return error; }` : body}
    }`;
    const {select: original} = await asModule(source);
    const input = join(root, name + '.js');
    writeFileSync(input, source);
    for (const api of joint ? [18] : [12, 18]) for (const opt of [0, 2]) {
      const output = join(root, `${name}-API${api}-O${opt}`);
      const abc = output + '.abc';
      compile(input, abc, api, opt, 'js');
      execFileSync(structure, [abc, output, '--value-source', '--workers', '8', '--debug-artifacts']);
      const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = manifest.records.find(record => record.source_status !== 2);
      assert.ok(record?.source_complete, `${name}/O${opt}: ${JSON.stringify(record?.source_failure)}`);
      // Dynamic coercion belongs after the RHS in Ark. The native artifact
      // round-trips that opcode. Node checks behavior with primitive keys,
      // where ToPropertyKey cannot invoke user code between those reads.
      if (!joint) assert.equal(record.source_language, 'arkts');
      const artifact = join(output, record.source);
      assert.equal(computedDefinitions(abc), joint ? 4 : 2);
      if (!joint) {
        const rebuilt = output + '-rebuilt.abc';
        compile(artifact, rebuilt, api, opt, 'ts');
        assert.equal(computedDefinitions(rebuilt), 2);
      }
      const {select: restored} = await asModule(readFileSync(artifact, 'utf8'));
      for (const value of [null, undefined, false, 0, {value: 7}]) {
        for (const labels of [
          {code: '__proto__', reason: symbol, backup: 'unused'},
          {code: 'same', reason: 'same', backup: 'same'},
        ]) for (const failure of [
          null, 'keys.code', 'input.code', 'keys.reason', 'keys.backup',
          'input.reason', 'input.left', 'input.right',
          ...(joint ? ['helper.zero', 'helper.prior', 'input.ident', 'input.parent', 'input.subRecId',
            'keys.subRecId', 'input.item', 'input.nested', 'helper.defaultCategory'] : []),
        ]) {
          assert.deepEqual(observe(restored, failure, value, labels, joint),
            observe(original, failure, value, labels, joint), `${name}/API${api}/O${opt}/${failure}`);
          comparisons++;
        }
      }
    }
  }
  comparisons += await checkDeferredObservations();
  console.log(JSON.stringify({comparisons}));
} finally {
  rmSync(root, {recursive: true, force: true});
}
