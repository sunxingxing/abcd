import assert from 'node:assert/strict';
import {spawnSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';

const [structure, fixture] = process.argv.slice(2);
const temp = mkdtempSync(join(tmpdir(), 'abcd-generator-delegate-catch-'));
try {
  const out = join(temp, 'export');
  const exported = spawnSync(structure, [join(fixture, 'delegate-o0.abc'), out,
    '--workers', '8', '--debug-artifacts'], {encoding: 'utf8', timeout: 10_000});
  assert.equal(exported.status, 0, exported.stderr);
  const {records} = JSON.parse(readFileSync(join(out, 'manifest.json')));
  const source = records.filter(record => record.source_status !== 2);
  assert.equal(source.length, 1);
  assert.equal(source[0].source_status, 0, JSON.stringify(source[0]));
  const text = readFileSync(join(out, source[0].source), 'utf8');
  assert.match(text, /yield\*/);
  assert.match(text, /\bcatch\b/);
  const load = code => import('data:text/javascript;base64,' + Buffer.from(code).toString('base64'));
  const original = await load(readFileSync(join(fixture, 'delegate.js')));
  const recovered = await load(text);
  const drive = (module, mode, plan) => {
    const trace = [];
    const error = new Error(mode);
    const yielded = {done: false, get value() { assert.fail('read value of an unfinished delegate result'); }};
    const done = value => ({done: true, get value() { trace.push(['value', value]); return value; }});
    const absent = mode === 'absent-null' ? null : undefined;
    const custom = mode !== 'absent' && mode !== 'absent-null';
    let calls = 0;
    const iterator = {
      [Symbol.iterator]() { assert.equal(this, iterator); trace.push(['iterator']); return iterator; },
      get next() {
        trace.push(['lookup', 'next']);
        return function (value) {
          assert.equal(this, iterator);
          trace.push(['next', value]);
          if (mode === 'next-error') throw error;
          return ++calls === 1 ? yielded : done('normal completion');
        };
      },
      get throw() {
        trace.push(['lookup', 'throw']);
        if (!custom || mode === 'close-error') return absent;
        return function (value) {
          assert.equal(this, iterator);
          trace.push(['throw', value]);
          if (mode === 'throw-error') throw error;
          return done('throw completion');
        };
      },
      get return() {
        trace.push(['lookup', 'return']);
        if (!custom) return absent;
        return function (...args) {
          assert.equal(this, iterator);
          trace.push(['return', ...args]);
          if (mode === 'close-error') throw error;
          return mode === 'more' ? yielded : done('return completion');
        };
      },
    };
    const hooks = {report(caught) {
      assert.equal(this, hooks);
      trace.push(['catch', caught === error ? 'original error' : caught.constructor.name]);
    }};
    const generator = module.delegate(iterator, hooks);
    const results = plan.map(([method, value]) => {
      try {
        const result = generator[method](value);
        return result === yielded ? 'original result object' : [result.done, result.value];
      } catch (thrown) {
        return {thrown: thrown === error ? 'original error' :
            thrown instanceof Error ? thrown.constructor.name : thrown};
      }
    });
    return {trace, results};
  };
  const plans = [
    [['next'], ['next', 6]],
    [['next'], ['return', 7], ['next', 8]],
    [['next'], ['throw', 9], ['next', 10]],
    [['return', 11], ['next']],
  ];
  for (const mode of ['normal', 'more', 'absent', 'absent-null', 'next-error', 'throw-error', 'close-error'])
    for (const plan of plans)
      assert.deepEqual(drive(recovered, mode, plan), drive(original, mode, plan), mode);
} finally {
  rmSync(temp, {recursive: true, force: true});
}
