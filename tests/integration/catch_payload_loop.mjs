// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';

const {source} = JSON.parse(execFileSync(process.argv[2], ['--catch-payload-loop'], {encoding: 'utf8'}));
const recovered = Function(`return class Fixture { ${source} };`)().prototype.run;

function reference(choose) {
  for (;;) {
    const payload = choose();
    if (payload === undefined) return;
    if (choose(payload) !== false) return payload;
  }
}

function observe(run, values, votes, faultSite, thrown) {
  const trace = [];
  let row = 0;
  const choose = (...args) => {
    if (trace.length >= 2 * values.length + 1) assert.fail('repeated callback');
    trace.push(args);
    if (trace.length === faultSite) throw thrown;
    if (args.length === 0) return values[row];
    return votes[row++];
  };
  try {
    return {trace, value: run(choose), returned: true};
  } catch (error) {
    if (error instanceof assert.AssertionError) throw error;
    return {trace, value: error, returned: false};
  }
}

let cases = 0;
for (const payload of [{}, '', -0, 0n, false, null]) {
  const values = [payload, {}, undefined];
  for (const votes of [[true], [0], [false, true], [false, false]]) {
    for (const faultSite of [0, 1, 2, 3, 4, 5]) {
      for (const thrown of [undefined, {}]) {
        const expected = observe(reference, values, votes, faultSite, thrown);
        const actual = observe(recovered, values, votes, faultSite, thrown);
        assert.equal(actual.returned, expected.returned);
        assert.equal(actual.value, expected.value);
        assert.equal(actual.trace.length, expected.trace.length);
        for (let i = 0; i < actual.trace.length; ++i) {
          assert.equal(actual.trace[i].length, expected.trace[i].length);
          assert.equal(actual.trace[i][0], expected.trace[i][0]);
        }
        ++cases;
      }
    }
  }
}
console.log(JSON.stringify({cases}));
