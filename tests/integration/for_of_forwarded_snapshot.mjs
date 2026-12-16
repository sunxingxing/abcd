// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';

const [structure, compiler] = process.argv.slice(2);
const root = mkdtempSync(join(tmpdir(), 'abcd-forwarded-snapshot-'));
const loop = 'for (const item of iterable) { if (!choose(item)) continue; return item; }';
const forwarding = 'try { result = before(result); after(result); } catch (error) { throw error; }';
const iteration = `try { ${loop} } catch (error) { after(error); }`;
const relayed = transfer => `for (const item of iterable) {
  try { if (choose(item)) { ${transfer} } after(item); }
  catch (error) { throw error; }
}`;
const snapshotRelay = ({chain = false, observe = false} = {}) => {
  const transfer = `if (choose(item)) break;
    if (choose(result)) return result;`;
  const guarded = `try {
    result = before(item);
    result = before(result);
    after(after.snapshot);
    ${observe ? '' : transfer}
  } catch (error) { ${observe ? 'after(error); ' : ''}throw error; }
  ${observe ? transfer : ''}`;
  return `for (const item of iterable) {
    ${chain ? `try { ${guarded} } catch (error) { throw error; }` : guarded}
  }`;
};
const capturedCounter = update => `
  const reads = [], writes = [];
  for (let i = 0; i < 3; ${update}) {
    reads.push(() => i);
    writes.push(value => { i = value; });
  }
  writes[0](9);
  result = [reads[0](), reads[1](), reads[2]()];
`;
const bodies = {
  // Iterator setup happens after entering the catch. Only the nested
  // handler can observe failures from this loop's ordinary early exit.
  protectedInCatch: {body: `try { after('enter handler'); } catch (outer) {
    ${iteration} return outer;
  }`},
  breakInCatch: {body: `try { after('enter handler'); } catch (outer) {
    try { for (const item of iterable) { if (choose(item)) break; after(item); } }
    catch (inner) { return inner; }
    return before(outer);
  }`},
  sharedCatch: {reentry: true,
    body: `try { after('enter handler'); } catch (error) { ${loop} ${loop} return error; }`},
  sequential: {body: `${forwarding} ${iteration} after(result);`},
  disjoint: {body: `if (choose(result)) { ${iteration} } else { ${forwarding} }`},
  nested: {body: `${forwarding} try { ${loop} } catch (error) { throw error; }`},
  merged: {initial: 'choose(null) ? before(null) : null',
    body: `try { after(result); after(result); } catch (error) { throw error; } ${iteration}`},
  mergedChain: {initial: 'choose(null) ? before(null) : null',
    body: `try { try { after(result); if (choose(result)) after(1); } catch (error) { throw error; } }
      catch (error) { throw error; } ${iteration}`},
  relayedReturn: {initial: 'before(0)', reentry: true,
    body: `${relayed('return item;')} result = before(1); ${relayed('return item;')}`},
  relayedBreak: {initial: 'before(0)', reentry: true,
    body: `${relayed('break;')} result = before(1); ${relayed('break;')}`},
  privateSnapshot: {body: snapshotRelay(), readSnapshot: true},
  privateSnapshotChain: {body: snapshotRelay({chain: true}), readSnapshot: true},
  observedSnapshot: {body: snapshotRelay({observe: true}), readSnapshot: true},
  renewedAfterClose: {body: `${relayed('break;')} ${capturedCounter('++i')}`},
  renewedBeforeClose: {body: `${capturedCounter('i = i + 1')} ${relayed('break;')}`},
};

function trace(assess, selected, failure, selectedLoop) {
  const events = [];
  const exception = {}, entry = {};
  const identify = value => value === exception ? 'loop exception' : value === entry ? 'entry exception' : value;
  const count = new Map();
  const call = (name, input) => {
    events.push([name, identify(input)]);
    const occurrence = (count.get(name) ?? 0) + 1;
    count.set(name, occurrence);
    if (name === failure || `${name}:${occurrence}` === failure) throw exception;
  };
  const iterable = {[Symbol.iterator]() {
    call('acquire');
    let index = 0;
    const iterator = {
      get next() {
        call('read next');
        return function () {
          assert.equal(this, iterator);
          call(`step ${index}`);
          const item = ++index;
          return {get done() { call(`done ${item}`); return item > 2; },
            get value() { call(`value ${item}`); return item; }};
        };
      },
      get return() {
        call('read return');
        return function () {
          assert.equal(this, iterator);
          call('close');
          return {};
        };
      },
    };
    return iterator;
  }};
  const after = input => {
    if (input === 'enter handler') {
      call('enter handler');
      throw entry;
    }
    call(input === exception ? 'after exception' : 'after value', input);
  };
  Object.defineProperty(after, 'snapshot', {get() { call('read snapshot'); return 'snapshot'; }});
  try {
    const result = assess(iterable, input => { call('before', input); return `saved:${input}`; },
      input => {
        call(`choose ${input}`);
        return input === selected && (selectedLoop === undefined || selectedLoop === count.get('acquire'));
      },
      after);
    return {events, result: identify(result)};
  } catch (error) {
    assert.equal(error, exception);
    return {events, threw: true};
  }
}

let comparisons = 0;
try {
  for (const [name, {body, initial = 'null', reentry = false, readSnapshot = false}] of Object.entries(bodies)) {
    for (const observation of ['result', 'error']) {
      const code = `export function assess(iterable, before, choose, after) {
        let result = ${initial};
        try { ${body} } catch (error) { ${reentry ? 'after(error);' : ''} return ${observation}; }
        return result;
      }`;
      const expected = (await import('data:text/javascript,' + encodeURIComponent(code))).assess;
      const input = join(root, `${name}-${observation}.js`);
      writeFileSync(input, code);
      for (const level of [0, 1, 2]) {
        const label = `${name}-${observation}-O${level}`;
        const out = join(root, label);
        const abc = out + '.abc';
        execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=18',
          `--opt-level=${level}`, `--output=${abc}`, input]);
        execFileSync(structure, [abc, out, '--value-source', '--workers', '8']);
        const manifest = JSON.parse(readFileSync(join(out, 'manifest.json'), 'utf8'));
        const record = manifest.records.find(entry => entry.source_status !== 2);
        assert.ok(record.source_complete,
          `${label} ${JSON.stringify(record.source_failure ?? record.source_printing)}`);
        const recovered = readFileSync(join(out, record.source), 'utf8');
        const {assess} = await import('data:text/javascript,' + encodeURIComponent(recovered));
        const failures = [undefined, 'before', 'after value', 'after value:2', 'after exception', 'choose null',
          'acquire', 'read next', 'step 0', 'step 1', 'done 1', 'value 1', 'read return', 'close'];
        if (reentry) failures.push('before:2', 'acquire:2', 'read next:2', 'step 0:2', 'done 1:2', 'value 1:2', 'read return:2', 'close:2');
        if (readSnapshot) failures.push('before:2', 'read snapshot', 'read snapshot:2', 'choose saved:saved:1');
        const selections = readSnapshot ? [null, 1, 2, 3, 'saved:saved:1'] : [null, 1, 2, 3];
        for (const selected of selections)
          for (const selectedLoop of reentry ? [undefined, 2] : [undefined])
            for (const failure of failures) {
              assert.deepEqual(trace(assess, selected, failure, selectedLoop),
                trace(expected, selected, failure, selectedLoop), label);
              ++comparisons;
            }
      }
    }
  }
  console.log(`${comparisons} O0/O2 forwarded exception comparisons`);
} finally {
  rmSync(root, {recursive: true, force: true});
}
