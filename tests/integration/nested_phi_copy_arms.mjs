import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [structure, compiler] = process.argv.slice(2);
const root = mkdtempSync(join(tmpdir(), 'abcd-nested-copy-arms-'));
const cases = [
  {name: 'direct'},
  {name: 'retained-input', hasPhi: true},
  {name: 'async', hasPhi: true, async: true},
  {name: 'catch-member', hasPhi: true, async: true, catchMember: true},
  {name: 'four-paths', hasPhi: true, async: true, deep: true},
  {name: 'copy-free', hasPhi: true, async: true, catchMember: true, copyFree: true},
  {name: 'normal-observation', hasPhi: true, async: true, catchMember: true, normalRead: true},
];
const inputs = [null, undefined, 0, '', false, NaN, 'present', {id: 7}];

function fixture(test) {
  const value = test.hasPhi ? 'choose ? left : right' : 'left';
  const fallback = test.deep ? 'value === false ? (saved = "false", value) : value' : 'value';
  const argument = test.copyFree ? 'value ?? otherwise' :
    `value === null ? otherwise : (saved = value, value === undefined ? otherwise : ${fallback})`;
  const handler = test.catchMember ? 'audit.emit(saved ?? otherwise, error)' : 'audit(saved, error)';
  return `export ${test.async ? 'async ' : ''}function run(receiver, left, right, choose, otherwise, audit) {
  let saved = "early";
  const value = ${value};
  try {
    return receiver.action(left, right, ${argument}${test.normalRead ? ', saved' : ''});
  } catch (error) {
    return ${handler};
  }
}`;
}

async function observe(run, value, choose, fault) {
  const events = [];
  const failure = {origin: fault};
  const receiver = {
    get action() {
      events.push(['get', this === receiver]);
      if (fault === 'get') throw failure;
      return function (...args) {
        events.push(['call', this === receiver, ...args]);
        if (fault === 'call') throw failure;
        return args;
      };
    },
  };
  const audit = function (saved, error) {
    events.push(['audit', saved, error === failure]);
    return [saved, error.origin];
  };
  audit.emit = function (saved, error) {
    events.push(['audit.emit', this === audit, saved, error === failure]);
    if (fault === 'audit') throw failure;
    return [saved, error.origin];
  };
  try {
    const result = await run(receiver, value, 'other', choose, 'fallback', audit);
    return {events, result};
  } catch (error) {
    return {events, failure: error.origin, sameError: error === failure};
  }
}

let comparisons = 0;
try {
  for (const test of cases) {
    const code = fixture(test);
    const source = join(root, test.name + '.js');
    writeFileSync(source, code);
    const original = (await import('data:text/javascript,' + encodeURIComponent(code))).run;
    for (const level of [0, 2]) {
      const label = `${test.name}-O${level}`;
      const abc = join(root, label + '.abc');
      const output = join(root, label);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=24',
        `--opt-level=${level}`, `--output=${abc}`, source]);
      execFileSync(structure, [abc, output, '--debug-artifacts', '--workers', '8', '--value-source']);
      const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const records = manifest.records.filter(record => record.source_status !== 2);
      assert.equal(records.length, 1, label);
      const [record] = records;
      // Two ordinary downstream argument uses do not become exception-only.
      // If a later implementation proves both, still check their behavior.
      if (test.normalRead && !record.source_complete) {
        assert(record.source_failure?.call_reference, label);
        continue;
      }
      assert.equal(record.source_complete, true, label);
      const emitted = join(output, record.source);
      execFileSync(process.execPath, ['--check', emitted]);
      const recovered = (await import(pathToFileURL(emitted))).run;
      for (const value of inputs) {
        for (const choose of [false, true]) {
          for (const fault of ['normal', 'get', 'call', 'audit']) {
            assert.deepEqual(await observe(recovered, value, choose, fault),
              await observe(original, value, choose, fault), label);
            comparisons++;
          }
        }
      }
    }
  }
} finally {
  rmSync(root, {recursive: true, force: true});
}
console.log(JSON.stringify({comparisons}));
