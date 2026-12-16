// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const [structure, compiler] = process.argv.slice(2);
const dir = mkdtempSync(join(process.cwd(), 'abcd-completed-prefix-'));
const prefix = 'notify({first: input?.a, second: input?.b});';
const child = 'make(tag, {className: styles.priceInfo, children: input?.items.map(x => x)})';
const outer = content => `owner.create({title: "fixed", content: ${content}, confirmText: "fixed", onConfirm: () => notify()});`;
// A discarded call before the lookup is a separate statement. The same call
// inside an argument must remain after the lookup, even when it changes it.
const cases = new Map([
  ['object', prefix + outer(child)],
  ['array', prefix + outer(`make(tag, {children: [make(tag, {className: styles.description, children: input?.description}), ${child}]})`)],
  ['copy', prefix + `const target = owner; const value = input; ` + outer(child.replaceAll('input', 'value')).replace('owner.create', 'target.create')],
  ['branch', `if (input?.a) { ${prefix} } ` + outer(child)],
  ['argument', outer(`(notify({first: input?.a, second: input?.b}), ${child})`)],
  ['standalone', outer(child)],
]);
let serial = 0;
async function load(text, bindings) {
  globalThis.__completedPrefixBindings = bindings;
  const dependency = 'data:text/javascript,' + encodeURIComponent(
    `export const {owner, make, tag, notify} = globalThis.__completedPrefixBindings; // ${++serial}`);
  try {
    return (await import('data:text/javascript,' + encodeURIComponent(
      text.replaceAll(/(['"])\.\/dependency\1/g, JSON.stringify(dependency))))).factory;
  } finally {
    delete globalThis.__completedPrefixBindings;
  }
}

async function observe(text, present, mutate, fault) {
  const events = [];
  const marker = {};
  const step = (name, value) => {
    events.push(name);
    if (fault === name) throw marker;
    return value;
  };
  const invoke = name => function (value) {
    assert.equal(this, owner);
    step(name, null);
    events.push(JSON.stringify(value.content));
    value.onConfirm();
  };
  const owner = {get create() { return step('lookup', invoke('original')); }};
  const replace = name => {
    if (mutate) Object.defineProperty(owner, 'create', {configurable: true,
      get() { return step('lookup ' + name, invoke(name)); }});
  };
  const bindings = {
    owner, tag: 'tag',
    make(tag, props) { assert.equal(tag, 'tag'); return step('make', props); },
    notify(value) {
      if (value) {
        step('prefix', null);
        events.push(JSON.stringify(value));
        replace('from prefix');
      } else step('callback', null);
    },
  };
  const styles = {
    get priceInfo() { replace('from style'); return step('price style', 'price'); },
    get description() { return step('description style', 'description'); },
  };
  const input = present ? {
    get a() { return step('a', 1); }, get b() { return step('b', 2); },
    get description() { return step('description', 'text'); },
    get items() { return step('items', [3, 5]); },
  } : null;
  const factory = await load(text, bindings);
  let threw = false;
  try { factory(styles)(input); } catch (error) { assert.equal(error, marker); threw = true; }
  return {events, threw};
}

try {
  let comparisons = 0;
  for (const [name, body] of cases) {
    const original = `import {owner, make, tag, notify} from './dependency';
      export function factory(style) {
        const run = function(input) { ${body} }; const styles = style; return run;
      }`;
    const js = join(dir, `${name}.js`);
    writeFileSync(js, original);
    for (const level of [0, 1, 2]) {
      const label = `${name}-O${level}`;
      const abc = join(dir, `${label}.abc`);
      const out = join(dir, label);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', `--record-name=${name}`,
        '--target-api-version=18', `--opt-level=${level}`, `--output=${abc}`, js]);
      execFileSync(structure, [abc, out, '--value-source', '--language-source', '--debug-artifacts', '--workers', '8']);
      const {records} = JSON.parse(readFileSync(join(out, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.planned_source?.endsWith(`/${name}.mjs`));
      assert.equal(record?.source_complete, true, `${label}: ${JSON.stringify(record?.source_failure)}`);
      const recovered = readFileSync(join(out, record.source), 'utf8');
      for (const present of [false, true]) for (const mutate of [false, true]) {
        const {events} = await observe(original, present, mutate, null);
        for (const fault of [null, ...new Set(events.filter(event => !event.startsWith('{')))]) {
          assert.deepEqual(await observe(recovered, present, mutate, fault),
            await observe(original, present, mutate, fault), `${label}/${present}/${mutate}/${fault}`);
          ++comparisons;
        }
      }
    }
  }
  console.log(`Completed reference prefixes: ${comparisons} behavioral comparisons`);
} finally {
  rmSync(dir, {recursive: true, force: true});
}
