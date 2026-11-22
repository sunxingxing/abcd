import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, compiler] = process.argv.slice(2);
const cases = {
  stable: 'state = first(); return [x, state, next()];',
  completed: 'state = first(); state = [x, state, next()]; return consume(state);',
  twice: 'state = first(); const one = [x, state, next()]; state = next(); return [one, x, next()];',
  nested: 'state = first(); return [[x, state, next()], [state, x]];',
};
const catchCase = (name, body) => `
export function ${name}(first, next, consume, x) {
  let state;
  try { ${body} } catch (error) { return {state, error}; }
}`;
const source = Object.entries(cases).map(([name, body]) => catchCase(name, body)).join('\n');
const crossingSource = catchCase('crossing', 'return [x, state = first(), next()];');

function observe(fn, value, failure, inheritedSetter) {
  const error = new Error('original exception');
  let events = '', calls = 0, setterCalls = 0, consumed, result;
  function observeEvent(name) {
    events += `${name} `;
    if (name === failure) throw error;
  }
  const first = () => { observeEvent('first'); return value; };
  const next = () => { observeEvent(`next${++calls}`); return calls; };
  const consume = array => { consumed = array; observeEvent('consume'); return array; };
  const original = Object.getOwnPropertyDescriptor(Array.prototype, '0');
  try {
    if (inheritedSetter) Object.defineProperty(Array.prototype, '0', {
      configurable: true, set() { ++setterCalls; },
    });
    result = fn(first, next, consume, 19);
  } finally {
    if (inheritedSetter) {
      if (original) Object.defineProperty(Array.prototype, '0', original);
      else delete Array.prototype[0];
    }
  }
  assert.equal(setterCalls, 0);
  if (!Array.isArray(result)) {
    assert.equal(result.error, error);
    return {events, state: result.state, same: consumed !== undefined && result.state === consumed};
  }
  return {events, result, descriptors: Object.getOwnPropertyDescriptors(result), same: result === consumed};
}

const directory = mkdtempSync(join(tmpdir(), 'abcd-literal-catch-'));
function decompile(name, text, api, optimize) {
  const input = join(directory, `${name}.js`);
  const output = join(directory, `${name}-api${api}-O${optimize}`);
  const abc = `${output}.abc`;
  writeFileSync(input, text);
  execFileSync(compiler, ['--module', '--merge-abc', '--extension=js',
    `--target-api-version=${api}`, `--opt-level=${optimize}`, `--output=${abc}`, input]);
  execFileSync(engine, [abc, output, '--value-source']);
  const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
  return {output, row: manifest.records.find(record => record.source_status !== 2)};
}

try {
  const oracle = await import('data:text/javascript,' + encodeURIComponent(source));
  const crossingOracle = await import('data:text/javascript,' + encodeURIComponent(crossingSource));
  let comparisons = 0;
  for (const api of [12, 18]) for (const optimize of [0, 2]) {
    const {output, row} = decompile('literals', source, api, optimize);
    assert.ok(row?.source_complete && row.method_positions, JSON.stringify(row));
    const actual = await import(pathToFileURL(join(output, row.source)).href);
    for (const name of Object.keys(cases)) {
      for (const value of [undefined, 0, -0, NaN, null, {value: 7}]) {
        for (const failure of [undefined, 'first', 'next1', 'next2', 'next3', 'consume']) {
          for (const setter of [false, true]) {
            assert.deepEqual(observe(actual[name], value, failure, setter),
              observe(oracle[name], value, failure, setter), `${name} API${api} O${optimize} ${failure}`);
            ++comparisons;
          }
        }
      }
    }

    // The state update splits the original throws into two different snapshots.
    const crossing = decompile('crossing', crossingSource, api, optimize);
    const value = {value: 7};
    assert.equal(observe(crossingOracle.crossing, value, 'first', true).state, undefined);
    assert.equal(observe(crossingOracle.crossing, value, 'next1', true).state, value);
    if (crossing.row?.source_complete) {
      const recovered = await import(pathToFileURL(join(crossing.output, crossing.row.source)).href);
      for (const fault of [undefined, 'first', 'next1']) {
        assert.deepEqual(observe(recovered.crossing, value, fault, true),
          observe(crossingOracle.crossing, value, fault, true));
      }
    } else {
      const literalStagedStorage = 8; // EvaluationInputCheck::kLiteralStagedStorage
      assert.equal(crossing.row?.source_failure?.evaluation?.input_check,
        literalStagedStorage, JSON.stringify(crossing.row));
    }
  }
  console.log(`${comparisons} native literal catch comparisons and four crossing snapshot checks`);
} finally {
  rmSync(directory, {recursive: true, force: true});
}
