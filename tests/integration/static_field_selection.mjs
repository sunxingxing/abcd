// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const [engine, compiler] = process.argv.slice(2);
const a = 'source.read().info.a';
const b = 'source.read().info.b';
const fields = `static a = ${a} ?? []; static b = ${b} ?? [];`;
const variants = {
  empty: `static ready; static pending = []; ${fields}`,
  inherited: fields,
  fallbackCall: `static a = ${a} ?? source.fallback(); static b = ${b} ?? [];`,
  guarded: `static a = source.flag ? (${a} ?? []) : source.other;`,
  receiver: 'static a = this.lookup() ?? []; static lookup() { return source.read().info.a; }',
  leaked: `static ready; static { source.observe(this); } ${fields}`,
  optionalDefault: 'static a = source.select()?.item ?? 42; static b = this.a;',
  optionalDefaultCall: 'static a = source.select()?.[source.key()] ?? source.fallback();',
  optionalFields: 'static a = source.select()?.item; static b = this.a;',
  optionalComputed: 'static a = source.select()?.[source.key()];',
  optionalMemberCall: 'static a = source.select()?.run(source.argument());',
  optionalValueCall: 'static a = (0, source.callable)?.(source.argument());',
  retainedReference: 'static a = source.callable?.(source.argument());',
};
const harness = '__abcdStaticFieldSelection';
const moduleUrl = text => 'data:text/javascript;base64,' + Buffer.from(text).toString('base64');
const template = (body, base = false, prefix = '') =>
  `import {source${base ? ', Base' : ''}} from "./support.js";
${prefix}export class A${base ? ' extends Base' : ''} { ${body} }`;
const cases = Object.fromEntries(Object.entries(variants).map(([name, body]) =>
  [name, template(body, name === 'inherited' || name === 'leaked')]));
const externalStore = template(`static a = (saved = ${a}) ?? []; static b = saved;`, false, 'let saved;\n');
const externalOptionalStore = template('static a = (saved = source.select())?.item; static b = saved;', false, 'let saved;\n');
const selectedIdentity = Symbol();
let moduleId = 0;

async function observe(text, left, right, gate, fault) {
  const events = [];
  const thrown = new Error('initializer failed');
  let exposed;
  const at = (site, result) => {
    events.push(site);
    if (site === fault) throw thrown;
    return result;
  };
  class Base {}
  for (const key of ['a', 'b']) Object.defineProperty(Base, key, {set(value) {
    at(`setter ${key}`, value);
  }});
  const selected = {
    get item() { return at('get item', left); },
    get run() { return at('get run', function (value) {
      return at(this === selected ? 'call run' : 'wrong run receiver', value);
    }); },
  };
  const source = {
    get read() {
      return at('lookup read', function () {
        at(this === source ? 'call read' : 'wrong read receiver');
        return {get info() {
          return at('get info', {get a() { return at('get a', left); }, get b() { return at('get b', right); }});
        }};
      });
    },
    get flag() { return at('get flag', gate); },
    get other() { return at('get other', 'other'); },
    fallback() { return at('fallback', 'new fallback'); },
    observe(owner) { exposed = owner; at('expose class'); },
    select() { return at('select', gate ? selected : left === null ? null : undefined); },
    key() { return at('key', 'item'); },
    argument() { return at('argument', right); },
    get callable() { return at('get callable', gate ? function (value) {
      return at(this === undefined ? 'call detached' : this === source ? 'call member' : 'wrong callable receiver', value);
    } : left === null ? null : undefined); },
  };
  const properties = ['ready', 'pending', 'a', 'b'];
  const own = owner => {
    const descriptors = Object.getOwnPropertyDescriptors(owner);
    return properties.map(key => {
      const descriptor = descriptors[key];
      if (!descriptor) return undefined;
      return descriptor.value === selected ? {...descriptor, value: selectedIdentity} : {...descriptor};
    });
  };
  globalThis[harness] = {source, Base};
  const support = moduleUrl(`export const {source, Base} = globalThis.${harness};\n// ${++moduleId}`);
  assert.ok(text.includes('"./support.js"'));
  try {
    const {A} = await import(moduleUrl(text.replaceAll('"./support.js"', JSON.stringify(support))));
    const values = own(A);
    return {events, values, sameValue: Object.is(A.a, A.b), leaked: A === exposed};
  } catch (error) {
    assert.equal(error, thrown);
    return {events, interrupted: true, leaked: exposed && own(exposed)};
  } finally {
    delete globalThis[harness];
  }
}

const scratch = mkdtempSync(join(process.cwd(), 'abcd-static-field-selection-'));
let compared = 0;
try {
  for (const [name, text] of Object.entries({...cases, externalStore, externalOptionalStore})) {
    const input = join(scratch, `${name}.js`);
    writeFileSync(input, text);
    for (const version of [12, 18]) for (const opt of [0, 1, 2]) {
      const label = `${name}-api${version}-O${opt}`;
      const output = join(scratch, label);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', `--target-api-version=${version}`,
        `--opt-level=${opt}`, `--output=${output}.abc`, input]);
      execFileSync(engine, [`${output}.abc`, output, '--debug-artifacts', '--workers', '8']);
      const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const [record] = manifest.records.filter(row => row.source_status !== 2);
      assert.equal(record.source_complete, true,
        `${label}: ${JSON.stringify(record.source_printing ?? record.source_failure)}`);
      const recovered = readFileSync(join(output, record.source), 'utf8');
      for (const value of [undefined, null, false, '', -0, NaN, Object.freeze({kept: true})]) {
        for (const gate of [true, false]) for (const right of [undefined, 7]) {
          const expected = await observe(text, value, right, gate);
          assert.deepEqual(await observe(recovered, value, right, gate), expected, label);
          ++compared;
          for (const fault of new Set(expected.events)) {
            assert.deepEqual(await observe(recovered, value, right, gate, fault),
              await observe(text, value, right, gate, fault), `${label} ${fault}`);
            ++compared;
          }
        }
      }
    }
  }
  const inherited = cases.inherited;
  const wrongSetter = inherited.replace(`static a = ${a} ?? [];`, `static { this.a = ${a} ?? []; }`);
  assert.notDeepEqual(await observe(wrongSetter, undefined, undefined, true),
    await observe(inherited, undefined, undefined, true));
  const duplicate = inherited.replace(a, `(source.read(), ${a})`);
  assert.notDeepEqual(await observe(duplicate, 1, undefined, true), await observe(inherited, 1, undefined, true));
  assert.notDeepEqual(await observe(cases.optionalValueCall, 1, undefined, true),
    await observe(cases.retainedReference, 1, undefined, true));
  console.log(`${compared} static field initializer comparisons`);
} finally {
  rmSync(scratch, {recursive: true, force: true});
}
