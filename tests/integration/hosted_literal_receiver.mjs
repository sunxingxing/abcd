import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';

const [probe, compiler] = process.argv.slice(2);
const directory = mkdtempSync(join(tmpdir(), 'abcd-hosted-literal-'));
const cases = {
  caught: 'try { return [...make().collect(source || {}), ...tail]; } catch (e) { return report(e); }',
  twoCall: 'return [...make().collect(source || {}), ...make().collect(tail || {})];',
};
const load = async text => (await import(`data:text/javascript,${encodeURIComponent(text)}`)).run;
function observe(run, source, fail) {
  const trace = [];
  const fault = {};
  const mark = event => {
    trace.push(event);
    if (trace.length === fail) throw fault;
  };
  let count = 0;
  const make = () => {
    const number = ++count;
    mark(`make ${number}`);
    const receiver = {get collect() {
      mark(`lookup ${number}`);
      return function(value) {
        assert.equal(this, receiver);
        mark(`collect ${number}`);
        return [value === 7 ? 7 : number];
      };
    }};
    return receiver;
  };
  const tail = {[Symbol.iterator]() {
    mark('iterator');
    let done = false;
    return {next() {
      mark('next');
      const step = {done, get value() { mark('value'); return 3; }};
      done = true;
      return step;
    }};
  }};
  try {
    const result = run(make, source, tail, error => {
      assert.equal(error, fault);
      trace.push('catch');
      return fault;
    });
    return {trace, result: result === fault ? 'caught' : result};
  } catch (error) {
    assert.equal(error, fault);
    return {trace, result: 'thrown'};
  }
}

try {
  let comparisons = 0;
  for (const [name, body] of Object.entries(cases)) {
    const source = `export function run(make,source,tail,report) { ${body} }`;
    const path = join(directory, `${name}.js`);
    writeFileSync(path, source);
    const original = await load(source);
    for (const level of [0, 2]) {
      const abc = join(directory, `${name}-O${level}.abc`);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=24',
        `--opt-level=${level}`, `--output=${abc}`, path]);
      const recovered = await load(execFileSync(probe, ['--hosted-literal', abc], {encoding: 'utf8'}));
      for (const value of [0, 7]) {
        const originalTrace = observe(original, value, 0).trace;
        for (let fail = 0; fail <= originalTrace.length; ++fail) {
          assert.deepEqual(observe(recovered, value, fail), observe(original, value, fail),
            `${name}/O${level}/${value}/${fail}`);
          ++comparisons;
        }
      }
    }
  }
  console.log(`${comparisons} hosted array and receiver comparisons`);
} finally {
  rmSync(directory, {recursive: true, force: true});
}
