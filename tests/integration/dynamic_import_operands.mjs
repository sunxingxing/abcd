// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';

const load = path => import('data:text/javascript;base64,' + readFileSync(path).toString('base64'));
const [original, emitted] = await Promise.all(process.argv.slice(2).map(load));
let sequence = 0;

async function observe(module, method, fail) {
  const trace = [];
  const sentinel = new Error('original exception');
  globalThis.importOperandOracle = {trace, sentinel, fail};
  const specifier = 'data:text/javascript,' + encodeURIComponent(`
    const {trace, sentinel, fail} = globalThis.importOperandOracle;
    trace.push('load');
    if (fail === 'load') throw sentinel;
    export const task = {
      get run() {
        trace.push('get run');
        if (fail === 'run-getter') throw sentinel;
        return function(value) {
          trace.push(this === task ? 'run receiver' : 'wrong run receiver');
          if (fail === 'run-reject') return Promise.reject(sentinel);
          return Promise.resolve(value + 7);
        };
      },
    };
    export default 19;
  `) + '#' + sequence++;
  const base = {
    get finish() {
      trace.push('get finish');
      if (fail === 'finish-getter') throw sentinel;
      return function(first, second) {
        trace.push(this === base ? 'finish receiver' : 'wrong finish receiver');
        if (fail === 'invoke') throw sentinel;
        return [first, typeof second === 'object' ? second.default : second];
      };
    },
    get Finish() {
      trace.push('get constructor');
      if (fail === 'finish-getter') throw sentinel;
      return function(first, second) {
        trace.push(new.target ? 'construct' : 'wrong constructor');
        if (fail === 'invoke') throw sentinel;
        return [first, second];
      };
    },
  };
  const options = {
    get kind() {
      trace.push('get first argument');
      if (fail === 'first-argument') throw sentinel;
      return 5;
    },
  };
  const request = () => {
    trace.push('request');
    if (fail === 'request') throw sentinel;
    return specifier;
  };
  const onError = error => {
    trace.push(error === sentinel ? 'catch original' : 'wrong caught value');
    return 41;
  };
  try {
    const result = method === 'independent'
      ? await module.independent(base, request, () => trace.push('independent effect'))
      : await module[method](base, options, request, 11, onError);
    return {trace, result};
  } catch (error) {
    return {trace, error: error === sentinel ? 'original' : String(error)};
  }
}

let cases = 0;
for (const method of ['call', 'checked', 'construct']) {
  for (const fail of ['none', 'finish-getter', 'first-argument', 'request', 'load', 'run-getter', 'run-reject', 'invoke']) {
    assert.deepEqual(await observe(emitted, method, fail), await observe(original, method, fail), `${method}/${fail}`);
    cases++;
  }
}
for (const fail of ['none', 'request', 'load', 'invoke']) {
  const prior = await observe(original, 'independent', fail);
  const actual = await observe(emitted, 'independent', fail);
  assert.deepEqual(actual, prior);
  if (fail === 'none') {
    assert.deepEqual(actual.trace, ['request', 'independent effect', 'get finish', 'load', 'finish receiver']);
  }
  cases++;
}
console.log(JSON.stringify({cases, exclusions: ['ark-dynamic-import-coercion-timing', 'ark-native-cjs-namespace']}));
