import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {dirname, join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, compiler] = process.argv.slice(2);
const provider = 'export let codec; export function install(value) { codec = value; }';
const source = `import {codec} from './codec.mjs';
export function nested(input, recover) {
  try {
    const saved = input.flag();
    input.between();
    return [{kind: 1, code: input.code, value: saved ? codec.left(input) : codec.right(input)}];
  } catch (error) { return recover(error); }
}
export function outside(input, recover) {
  const saved = input.flag();
  try {
    return {code: input.code, value: saved ? codec.left(input) : codec.right(input)};
  } catch (error) { return recover(error); }
}
export async function suspended(input, recover) {
  try {
    const saved = await input.flag();
    if (input.allowed) {
      return [{kind: 1, code: input.code, value: saved ? codec.left(input) : codec.right(input)}];
    }
    return [];
  } catch (error) { return recover(error); }
}`;

async function observe(run, install, name, value, allowed, fault) {
  const trace = [];
  const sentinel = Symbol('failure');
  const event = (site, result) => {
    trace.push(site);
    if (site === fault) throw sentinel;
    return result;
  };
  const phase = side => function (argument) {
    assert.equal(this, codec);
    assert.equal(argument, input);
    return event(side, side);
  };
  const codec = {
    get left() { return event('get left', phase('left')); },
    get right() { return event('get right', phase('right')); },
  };
  const input = {
    flag() {
      assert.equal(this, input);
      return event('flag', name === 'suspended' ? {then(resolve, reject) {
        trace.push('resume');
        if (fault === 'resume') reject(sentinel);
        else resolve(value);
      }} : value);
    },
    between() { assert.equal(this, input); event('between'); },
    get allowed() { return event('allowed', allowed); },
    get code() { return event('code', 42); },
  };
  install(codec);
  try {
    const result = await run(input, error => {
      assert.equal(error, sentinel);
      return event('catch', 'caught');
    });
    const object = Array.isArray(result) ? result[0] : result;
    const fields = object && typeof object === 'object'
      ? Object.getOwnPropertyDescriptors(object) : undefined;
    return {trace, result, fields};
  } catch (error) {
    assert.equal(error, sentinel);
    return {trace, escaped: true};
  }
}

const root = mkdtempSync(join(tmpdir(), 'abcd-retained-literal-predicate-'));
const load = file => import(pathToFileURL(file));
try {
  const fixture = join(root, 'predicate.js');
  writeFileSync(fixture, source);
  writeFileSync(join(root, 'original.mjs'), source);
  writeFileSync(join(root, 'codec.mjs'), provider);
  const expected = await load(join(root, 'original.mjs'));
  const reference = await load(join(root, 'codec.mjs'));
  let compared = 0;
  for (const api of [12, 18]) for (const level of [0, 2]) {
    const out = join(root, `api${api}-O${level}`);
    execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', `--target-api-version=${api}`,
      `--opt-level=${level}`, `--output=${out}.abc`, fixture]);
    execFileSync(engine, [`${out}.abc`, out, '--value-source']);
    const {records} = JSON.parse(readFileSync(join(out, 'manifest.json'), 'utf8'));
    const record = records.find(row => row.source_status !== 2);
    assert.ok(record?.source_complete, `API ${api}/O${level}: ${JSON.stringify(record?.source_failure)}`);
    const generated = join(out, record.source);
    writeFileSync(join(dirname(generated), 'codec.mjs'), provider);
    const actual = await load(generated);
    const generatedProvider = await load(join(dirname(generated), 'codec.mjs'));
    for (const name of ['nested', 'outside', 'suspended']) {
      for (const value of [undefined, null, false, 0, '', true, Symbol('flag')]) {
        for (const allowed of name === 'suspended' ? [false, true] : [true]) {
          for (const fault of [undefined, 'flag', 'resume', 'between', 'allowed', 'code',
            'get left', 'left', 'get right', 'right']) {
            assert.deepEqual(await observe(actual[name], generatedProvider.install, name, value, allowed, fault),
              await observe(expected[name], reference.install, name, value, allowed, fault),
              `${name}/API ${api}/O${level}/${fault}`);
            ++compared;
          }
        }
      }
    }
  }
  console.log(`${compared} retained predicate behavior comparisons`);
} finally {
  rmSync(root, {recursive: true, force: true});
}
