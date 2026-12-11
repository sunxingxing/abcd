// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { basename, dirname, join } from 'node:path';

const source = process.argv[2];
const threePaths = basename(source) === 'three_paths.js';
const url = text => 'data:text/javascript;base64,' + Buffer.from(text).toString('base64');
const dependencyUrl = url(readFileSync(join(dirname(source), 'dependency.js'), 'utf8'));
const dependency = await import(dependencyUrl);
const load = path => import(url(readFileSync(path, 'utf8')
  .replace(/(['"])\.\/dependency\.js\1/g, JSON.stringify(dependencyUrl))));
const original = await load(source);
const candidate = process.argv[3] ? await load(process.argv[3]) : undefined;

async function verify(run) {
  let cases = 0;
  for (const flag of [undefined, '', 'x', 'y', 'other', {}]) {
    const selected = !flag || flag === 'x' || (threePaths && flag === 'y');
    for (const fail of [undefined, 'wait.get', 'wait.call', 'wait.resume', 'flag',
      'call.get', 'start', 'numeric', 'arm', 'end', 'stop', 'call']) {
      const log = [];
      const error = {};
      const result = {};
      const initial = {};
      const first = {};
      const second = {};
      const arm = selected ? 'yes' : 'no';
      const events = ['wait.get', 'wait.call', 'wait.resume', 'flag', 'call.get',
        'start', 'numeric', arm, 'numeric', 'end', 'stop', 'call'];
      const touch = name => {
        log.push(name);
        if (fail === name || (fail === 'arm' && name === arm)) throw error;
      };
      dependency.setBindings(initial, initial);
      const input = {
        get wait() {
          touch('wait.get');
          return async function() {
            assert.equal(this, input);
            touch('wait.call');
            await Promise.resolve();
            touch('wait.resume');
          };
        },
        get flag() { touch('flag'); return flag; },
        get start() {
          touch('start');
          Object.defineProperty(owner, 'call', { value() { assert.fail('callee was reread'); } });
          return 'start';
        },
        get yes() { touch('yes'); return 'yes'; },
        get no() { touch('no'); dependency.setBindings(first, second); return 'no'; },
        get end() { touch('end'); return 'end'; },
        get stop() { touch('stop'); return 'stop'; },
      };
      const owner = { get call() {
        touch('call.get');
        return function(arg) {
          assert.equal(this, owner);
          touch('call');
          assert.deepEqual(Object.keys(arg), ['before', 'rows', 'after']);
          assert.equal(arg.before, 'start');
          assert.equal(arg.after, 'stop');
          assert.equal(arg.rows.length, 2);
          const expected = { a: -7, tail: [arm], last: arm };
          if (!selected) {
            Object.assign(expected, { first, second });
            assert.equal(arg.rows[0].value.first, first);
            assert.equal(arg.rows[0].value.second, second);
          }
          assert.deepEqual(arg.rows[0].value, expected);
          assert.deepEqual(arg.rows[1].value, { a: -7, tail: ['end'], last: 'end' });
          for (const row of arg.rows) assert.equal(row.action(), flag);
          return result;
        };
      }};
      const number = { [Symbol.toPrimitive]() { touch('numeric'); return 7; } };
      assert.equal(await run(input, owner, number), fail ? error : result);
      const stop = events.indexOf(fail === 'arm' ? arm : fail);
      assert.deepEqual(log, stop < 0 ? events : events.slice(0, stop + 1));
      ++cases;
    }
  }
  return cases;
}

const cases = await verify(original.run);
if (candidate) assert.equal(await verify(candidate.run), cases);
console.log(JSON.stringify({ cases, decompiled: !!candidate }));
