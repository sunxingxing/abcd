// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, compiler] = process.argv.slice(2);
const check = 'if (work.stop() || work.secondary()) { work.exit(); break; }';
const loop = `if (work.enter()) { do { ${check} await work.step(); } while (work.more()); }
  return work.finish();`;
const caught = body => `try { ${body} } catch (error) { return error; }`;
// Bypass and exhaustion share a landing. A successful search skips it.
const search = `found: {
  if (work.enter()) while (work.more()) {
    if (work.stop()) { work.exit(); break found; }
    work.step();
  }
  work.other();
}`;
const recoveredStep = 'try { work.third(); } catch (error) { work.other(error); } work.step();';
const iterate = `for (const value of work.values()) {
  if (value.done) break;
  work.visit(value);
}`;
const variants = {
  beforeSearch: ['function', iterate + search + ' return work.finish();'],
  afterSearch: ['function', search + iterate + ' return work.finish();'],
  insideSearch: ['function', search.replace('work.step();', iterate + ' work.step();') + ' return work.finish();'],
  protectedSearch: ['function', search.replace('work.step();',
    'try {' + iterate + '} catch (error) { work.other(error); } work.step();') + ' return work.finish();'],
  returnHandler: ['function', search.replace('work.step();', caught('work.third();') + ' work.step();') + ' return work.finish();'],
  throwHandler: ['function', search.replace('work.step();',
    'try { work.third(); } catch (error) { work.other(error); throw error; } work.step();') + ' return work.finish();'],
  awaitReturnHandler: ['async function', search.replace('work.step();', caught('work.third();') + ' await work.step();') + ' return work.finish();'],
  nestedCatch: ['function', search.replace('work.step();', recoveredStep) + ' return work.finish();'],
  nestedAwait: ['async function', caught(search.replace('work.step();',
    recoveredStep.replace('work.step();', 'await work.step();')) + ' return work.finish();')],
  sharedExit: ['function', caught(`${search} return work.finish();`)],
  laterHandler: ['function', `${search} ${caught('return work.finish();')}`],
  plainExit: ['function', `${search} return work.finish();`],
  synchronous: ['function', caught(loop.replace('await work.step()', 'work.step()'))],
  suspending: ['async function', loop],
  protectedLoop: ['async function', caught(loop)],
  threePredecessors: ['async function', loop.replace('work.secondary()', 'work.secondary() || work.third()')],
  separateArms: ['async function', loop.replace(check, `${check} if (work.third()) { work.other(); break; }`)],
  innerCatch: ['async function', loop.replace('await work.step();',
    'try { await work.step(); } catch (error) { work.other(error); break; }')],
};

async function observe(run, route, failure) {
  const events = [];
  const sentinel = new Error('body failure');
  const visit = name => {
    events.push(name);
    if (failure === name) throw sentinel;
  };
  let count = 0;
  let status = 'exhausted';
  const work = {
    *values() {
      visit('start');
      try {
        yield {done: false};
        yield {done: route === 'late'};
      } finally {
        visit('closed');
      }
    },
    visit(value) { assert.equal(value.done, false); visit('visit'); },
    enter() { visit('enter'); return route !== 'bypass'; },
    stop() { visit('stop'); return route === 'stop'; },
    secondary() { visit('secondary'); return route === 'secondary' || (route === 'late' && count === 1); },
    third() { visit('third'); return route === 'third'; },
    exit() { assert.equal(this, work); visit('exit'); status = 'break'; },
    other(caught) {
      assert.equal(this, work);
      assert.ok(caught === undefined || caught === sentinel);
      visit(caught ? 'caught step' : 'other');
      status = caught ? 'caught' : 'other';
    },
    step() {
      assert.equal(this, work);
      visit('step');
      count++;
      return {get then() {
        visit('then getter');
        return (resolve, reject) => {
          visit('then call');
          if (failure === 'reject') reject(sentinel);
          else resolve('resumed');
        };
      }};
    },
    more() { visit('more'); return count < 2; },
    finish() { assert.equal(this, work); visit('finish'); return status; },
  };
  try {
    const result = await run(work);
    return {events, result: result === sentinel ? 'caught sentinel' : result};
  } catch (error) {
    assert.equal(error, sentinel);
    return {events, thrown: true};
  }
}

const scratch = mkdtempSync(join(process.cwd(), 'abcd-projected-loop-exit-'));
let compared = 0;
try {
  const source = Object.entries(variants).map(([name, [form, body]]) =>
    `export ${form} ${name}(work) { ${body} }`).join('\n');
  const input = join(scratch, 'projected_loop_exit.js');
  writeFileSync(input, source);
  const expected = await import('data:text/javascript,' + encodeURIComponent(source));
  for (const level of [0, 1, 2]) {
    const out = join(scratch, `O${level}`);
    execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=18',
      `--opt-level=${level}`, `--output=${out}.abc`, input]);
    execFileSync(engine, [`${out}.abc`, out, '--value-source', '--workers', '8']);
    const manifest = JSON.parse(readFileSync(join(out, 'manifest.json'), 'utf8'));
    const [record] = manifest.records.filter(row => row.source_status !== 2);
    assert.equal(record.source_complete, true, `O${level}: ${JSON.stringify(record.source_failure)}`);
    const actual = await import(pathToFileURL(join(out, record.source)));
    for (const name of Object.keys(variants)) {
      for (const route of ['bypass', 'stop', 'secondary', 'third', 'late', 'exhausted']) {
        for (const failure of [undefined, 'enter', 'stop', 'secondary', 'third', 'exit', 'other', 'step',
          'then getter', 'then call', 'reject', 'caught step', 'more', 'finish', 'start', 'visit', 'closed']) {
          assert.deepEqual(await observe(actual[name], route, failure), await observe(expected[name], route, failure),
            `${name}/O${level} ${route}, ${failure}`);
          compared++;
        }
      }
    }
  }
} finally {
  rmSync(scratch, {recursive: true, force: true});
}
console.log(`${compared} O0/O2 projected loop exit behavior comparisons`);
