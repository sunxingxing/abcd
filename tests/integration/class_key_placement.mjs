import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdirSync, mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const [engine, compiler, output] = process.argv.slice(2);
mkdirSync(output, {recursive: true});
const root = mkdtempSync(join(output, 'class-key-placement-'));
const heritageOrder = 0;
const staticInstallationOrder = 1;
const cases = [
  ['instance', false, false, false, []],
  ['static-number', false, true, true, []],
  ['static', false, true, false, [staticInstallationOrder]],
  ['derived-instance', true, false, false, [heritageOrder]],
  ['derived-static-number', true, true, true, [heritageOrder]],
  ['derived-static', true, true, false, [heritageOrder, staticInstallationOrder]],
];

const asModule = text => import(`data:text/javascript;base64,${Buffer.from(text).toString('base64')}`);

function observe(make, isStatic, numeric, fault) {
  const events = [];
  const key = numeric ? 12 : Symbol('key');
  const sentinel = {};
  const sourceKey = () => {
    events.push('read');
    if (fault === 'read') throw sentinel;
    return {[Symbol.toPrimitive](hint) {
      events.push(hint);
      if (fault === 'convert') throw sentinel;
      return key;
    }};
  };
  if (fault) {
    assert.throws(() => make(sourceKey), error => error === sentinel);
    return events;
  }
  const restored = make(sourceKey);
  const owner = isStatic ? restored : restored.prototype;
  const descriptor = Object.getOwnPropertyDescriptor(owner, key);
  assert.equal(descriptor.get.call(owner), owner);
  return [...events, descriptor.get.name, descriptor.get.length, descriptor.enumerable, descriptor.configurable];
}

try {
  for (const [label, derived, isStatic, numeric, issues] of cases) {
    const heritage = derived ? ' extends base()' : '';
    const constructor = derived ? 'constructor() { super(); }' : '';
    const key = numeric ? '+key()' : 'key()';
    const text = `export function make(${derived ? 'base, ' : ''}key) {
      return class${heritage} { ${constructor} ${isStatic ? 'static ' : ''}get [${key}]() { return this; } };
    }`;
    const input = join(root, `${label}.js`);
    writeFileSync(input, text);
    for (const optimization of [0, 2]) {
      const name = `${label}-O${optimization}`;
      const abc = join(root, `${name}.abc`);
      const destination = join(root, name);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=24',
        `--opt-level=${optimization}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, destination, '--workers', '8', '--debug-artifacts']);
      const manifest = JSON.parse(readFileSync(join(destination, 'manifest.json'), 'utf8'));
      const records = manifest.records.filter(record => record.source_status !== 2);
      assert.equal(records.length, 1, name);
      const [record] = records;
      if (issues.length) {
        assert.equal(record.source_status, 3, name);
        const checks = record.source_failure.causes.filter(cause => cause.domain === 'abcd::source::ClassKeyPlacementError');
        assert.deepEqual(checks.map(cause => cause.value), issues, name);
        const location = record.source_failure.tree.location;
        assert.ok(location.pc > 0 && Number.isInteger(location.operation), name);
        assert.equal(record.source_failure.pc, location.pc, name);
        continue;
      }
      assert.equal(record.source_status, 0, name);
      const actual = await asModule(readFileSync(join(destination, record.source)));
      const expected = await asModule(text);
      for (const fault of [null, 'read', 'convert'])
        assert.deepEqual(observe(actual.make, isStatic, numeric, fault), observe(expected.make, isStatic, numeric, fault), name);
    }
  }
} finally {
  rmSync(root, {recursive: true, force: true});
}
