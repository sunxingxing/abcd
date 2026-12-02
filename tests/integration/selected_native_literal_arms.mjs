import assert from 'node:assert/strict';
import { execFileSync } from 'node:child_process';
import { mkdtempSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { join } from 'node:path';
import { pathToFileURL } from 'node:url';

const [engine, compiler, build] = process.argv.slice(2);
const first = '{ id: 1, params: [x, y, offset + (source.value ?? "")], suffix: "A" }';
const second = '{ id: 2, params: [x, offset + (source.value ?? "")], suffix: "B" }';
const selection = `flag ? ${first} : ${second}`;
const withoutSelection = text => text.replaceAll('(source.value ?? "")', 'source.value');
const bodies = {
  fields: `registry.get().use({ message: ${selection} });`,
  single: `registry.get().use({ message: flag ? ${first} : ${withoutSelection(second)} });`,
  array: `registry.get().use([${selection}]);`,
  plain: `registry.get().use({ message: ${withoutSelection(selection)} });`,
  observed: `const saved = ${selection}; registry.observe(saved); registry.get().use({ message: saved });`,
  mixed: `const saved = flag
    ? { id: 1, params: [x, y, offset + (source.value ?? "")] }
    : { id: 2, params: [offset + (source.value ?? "")] };
    registry.observeUnused(saved); registry.observeUnused(saved);
    registry.get().use({ message: ${selection} });`,
};
const module = body => `export function run(registry, source, flag, offset, x, y) {
  try { ${body} } catch (error) { registry.fallback(error); }
}`;
const load = async text => (await import('data:text/javascript;base64,' + Buffer.from(text).toString('base64'))).run;

function observe(run, flag, kind, replace, failAt) {
  const trace = [];
  const failure = {};
  const retained = [];
  const separate = [];
  const event = (name, value) => {
    trace.push(name);
    if (trace.length === failAt) throw failure;
    return value;
  };
  const receiver = {};
  const method = name => function (input) {
    event(name);
    assert.equal(this, receiver);
    const message = Array.isArray(input) ? input[0] : input.message;
    assert.deepEqual(Object.keys(message), ['id', 'params', 'suffix']);
    assert.equal(message.id, flag ? 1 : 2);
    if (retained.length) assert.equal(message, retained[0]);
    trace.push(message);
  };
  let current = method('call');
  Object.defineProperty(receiver, 'use', { get() { return event('member', current); } });
  const registry = {
    get() { assert.equal(this, registry); return event('receiver', receiver); },
    observe(value) { event('observe'); retained.push(value); },
    observeUnused(value) {
      event('observe separate');
      if (separate.length) assert.equal(value, separate[0]);
      else separate.push(value);
      trace.push(value);
    },
    fallback(error) { assert.equal(error, failure); event('catch'); },
  };
  const input = {
    get value() {
      event('value');
      if (replace) current = method('replacement');
      if (kind === 'object') return { [Symbol.toPrimitive]() { return event('right coercion', 2); } };
      if (kind === 'null') return null;
      return kind === 'zero' ? 0 : 'tail';
    },
  };
  const offset = { [Symbol.toPrimitive]() { return event('left coercion', 11); } };
  run(registry, input, flag, offset, 'x', 'y');
  return trace;
}

const directory = mkdtempSync(join(build, 'abcd-selected-native-literal-arms-'));
try {
  let cases = 0, mutantsDetected = 0;
  const lateLookup = `function late(registry, argument) { registry.get().use(argument); }
    ${module(bodies.fields.replace('registry.get().use(', 'late(registry, '))}`;
  const mutated = await load(lateLookup);
  for (const [name, body] of Object.entries(bodies)) {
    const source = module(body);
    const original = await load(source);
    const path = join(directory, `${name}.js`);
    writeFileSync(path, source);
    for (const api of [18, 24]) for (const level of [0, 2]) {
      const output = join(directory, `${name}-${api}-O${level}`);
      const abc = `${output}.abc`;
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', `--target-api-version=${api}`,
        `--opt-level=${level}`, `--output=${abc}`, path]);
      execFileSync(engine, [abc, output, '--debug-artifacts', '--workers', '8']);
      const { records } = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const executable = records.filter(record => record.source_status !== 2);
      assert.equal(executable.length, 1, `${name}/${api}/O${level}`);
      const [record] = executable;
      assert.equal(record.source_status, 0, JSON.stringify({ name, api, level, record }));
      const actual = (await import(pathToFileURL(join(output, record.source)))).run;
      for (const flag of [true, false]) for (const kind of ['object', 'null', 'zero', 'string']) {
        for (const replace of [false, true]) {
          const trace = observe(original, flag, kind, replace, 0);
          const last = trace.findIndex(value => value === 'call' || value === 'replacement') + 1;
          assert.ok(last > 0);
          for (let at = 0; at <= last; ++at) {
            assert.deepEqual(observe(actual, flag, kind, replace, at), observe(original, flag, kind, replace, at),
              `${name}/${api}/O${level}/${flag}/${kind}/${replace}/${at}`);
            ++cases;
          }
          if (name === 'fields' && JSON.stringify(observe(mutated, flag, kind, replace, 0)) !== JSON.stringify(trace))
            ++mutantsDetected;
        }
      }
    }
  }
  assert.ok(mutantsDetected > 0);
  console.log(JSON.stringify({ cases, mutantsDetected }));
} finally {
  rmSync(directory, { recursive: true, force: true });
}
