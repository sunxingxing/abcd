// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {dirname, join} from 'node:path';
import vm from 'node:vm';

const [structure, compiler, build] = process.argv.slice(2);
const merge = join(dirname(compiler), 'merge_abc');
const root = mkdtempSync(join(build, 'staged-initializer-selections-'));
const selected = "map.get(card.dimension) ?? ''";
const cast = `String(${selected})`;
const fields = "['name']: card?.name, ['ability']: card?.ability";
const object = `{${fields}, ['size']: ${cast}, ['flag']: false}`;
const alternate = "{['name']: alt.name, ['ability']: alt.ability, ['size']: alt.size, ['flag']: false}";
const fixtures = {
  'or-in-true-arm': 'return card.serviceType ? {name: card?.choice || alt.name} : {name: alt.ability};',
  'and-in-false-arm': 'return card.serviceType ? {name: alt.ability} : {name: card.choice && alt.name, tail: card.ability};',
  'multiple-fields': `return ${object};`,
  'external-choice': `const value = ${object}; return card.serviceType != null ? value : ${alternate};`,
  'one-field': `return {['size']: ${cast}, ['flag']: false};`,
  'selection-only': `return {${fields}, ['size']: ${selected}, ['flag']: false};`,
  'before-allocation': `const saved = ${selected}; return {${fields}, ['size']: String(saved), ['flag']: false};`,
  'named': `return {name: card?.name, ability: card?.ability, size: ${cast}, flag: false};`,
  'first-field': `return {['size']: ${cast}, ${fields}, ['flag']: false};`,
  'two-observers': `const value = ${object}; return card.serviceType != null ? [value, value] : ${alternate};`,
};
const source = body => `export function run(card, map, alt) {${body}}\n`;

async function compare(originalText, recoveredText) {
  const trace = [];
  const thrown = new Error('injected');
  let mapped, serviceType, fault, changed;
  const hit = (name, value) => {
    trace.push(name);
    if (fault === name) throw thrown;
    return value;
  };
  const casts = [value => hit('initial cast', 'old:' + String(value)),
    value => hit('replacement cast', 'new:' + String(value))];
  const context = vm.createContext(Object.defineProperty({}, 'String', {
    get() { return hit('cast lookup', casts[Number(changed)]); },
  }));
  const map = {get get() { return hit('member lookup', function (dimension) {
    assert.equal(this, map);
    assert.equal(dimension, 8);
    return hit('member call', mapped);
  }); }};
  const card = {
    get choice() { return hit('choice', mapped); },
    get name() { return hit('name', 'source'); },
    get ability() { return hit('ability', 'source ability'); },
    get dimension() { changed = true; return hit('dimension', 8); },
    get serviceType() { return hit('service type', serviceType); },
  };
  const alt = {
    get name() { return hit('alt name', 'alternate'); },
    get ability() { return hit('alt ability', 'alternate ability'); },
    get size() { return hit('alt size', 17); },
  };
  async function fromModule(text) {
    const module = new vm.SourceTextModule(text, {context});
    await module.link(() => assert.fail('unexpected import'));
    await module.evaluate();
    return module.namespace.run;
  }
  const original = await fromModule(originalText);
  const recovered = await fromModule(recoveredText);
  function observe(run) {
    changed = false;
    trace.length = 0;
    const shape = object => Reflect.ownKeys(object).map(key => [key, Object.getOwnPropertyDescriptor(object, key)]);
    try {
      const value = run(card, map, alt);
      const result = Array.isArray(value) ? [value.map(shape), value[0] === value[1]] : shape(value);
      return structuredClone({trace, result});
    } catch (error) {
      if (error !== thrown) throw error;
      return {trace: trace.slice(), escaped: true};
    }
  }
  let count = 0;
  for (mapped of [null, undefined, false, 0, '', 12]) for (serviceType of [null, undefined, 0, true]) {
    for (fault of [null, 'choice', 'name', 'ability', 'cast lookup', 'member lookup', 'dimension', 'member call',
      'initial cast', 'replacement cast', 'service type', 'alt name', 'alt ability', 'alt size']) {
      assert.deepEqual(observe(recovered), observe(original), JSON.stringify({mapped, serviceType, fault}));
      ++count;
    }
  }
  return count;
}

try {
  let comparisons = 0;
  for (const level of [0, 1, 2]) {
    const inputs = [];
    for (const [name, body] of Object.entries(fixtures)) {
      const input = join(root, `${name}.ts`);
      const proto = join(root, `${name}-O${level}.protoBin`);
      const typed = source(body).replace('(card, map, alt)', '(card: any, map: any, alt: any)');
      writeFileSync(input, typed);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=ts', '--use-define-semantic',
        '--target-api-version=24', `--opt-level=${level}`, `--record-name=&fixture/${name}&1.0.0`,
        `--source-file=${name}.ts`, '--outputProto', proto, input]);
      inputs.push(proto);
    }
    const list = join(root, 'modules.list');
    writeFileSync(list, inputs.join('\n') + '\n');
    const bundle = `staged-fields-O${level}.abc`;
    execFileSync(merge, ['--input', `@${list}`, '--output', bundle, '--outputFilePath', root]);
    const output = join(root, `export-O${level}`);
    const stats = JSON.parse(execFileSync(structure, [join(root, bundle), output, '--workers', '8',
      '--debug-artifacts'], {encoding: 'utf8'}));
    assert.equal(stats.workers, 8);
    const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
    const published = new Set();
    for (const record of manifest.records) {
      const metadata = JSON.parse(readFileSync(join(output, record.metadata), 'utf8'));
      const name = /^L&fixture\/([\w-]+)&1\.0\.0;$/.exec(metadata.descriptor)?.[1];
      if (!name) continue;
      assert(name in fixtures && !published.has(name), metadata.descriptor);
      published.add(name);
      assert.equal(record.source_status, 0, `O${level} ${name}: ${JSON.stringify(record.source_failure)}`);
      const recovered = readFileSync(join(output, record.source), 'utf8');
      if (level === 2 && name === 'before-allocation')
        assert.match(recovered, /if \([^{};]*\.get\([^{};]*\)\s*\{/, 'retain the earlier statement-backed choice');
      comparisons += await compare(source(fixtures[name]), recovered);
    }
    assert.equal(published.size, Object.keys(fixtures).length);
  }
  assert.equal(comparisons, 10080);
} finally {
  rmSync(root, {recursive: true, force: true});
}
