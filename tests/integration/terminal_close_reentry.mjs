// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import {pathToFileURL} from 'node:url';

const {reacquire} = await import(pathToFileURL(process.argv[2]));
const scenarios = [
  ['exhaust'], ['inner-break'], ['advance-break'], ['return-first'], ['return-second'],
  ['return-first', 'getter'], ['return-first', 'close'], ['return-first', 'value'],
  ['return-first', 'close', true], ['exhaust', 'step'], ['exhaust', 'exhausted'],
  ['exhaust', null, true], ['return-second', null, true],
];

async function observe(mode, fault, override = false) {
  const log = [];
  const issue = {};
  const action = (name, result) => (...args) => {
    log.push([name, ...args.map(value => value === issue ? 'issue' : value)]);
    if (name === fault) throw issue;
    return typeof result === 'function' ? result(...args) : result;
  };
  const batches = [0, 1].map(batch => ({
    [Symbol.iterator]() {
      log.push(['acquire', batch]);
      let sent = false;
      return {
        next() {
          log.push(['next', batch]);
          if (sent) return {done: true};
          sent = true;
          return {value: batch, done: false};
        },
        get return() {
          log.push(['getter', batch]);
          if (fault === 'getter') throw issue;
          return action('close', {done: true});
        },
      };
    },
  }));
  const actions = {
    initial: 0,
    test: action('test', item => (mode === 'return-first' && item === 0) || (mode === 'return-second' && item === 1)),
    value: action('value', item => item + 10),
    other: action('other', mode === 'inner-break'),
    advance: action('advance', mode === 'advance-break'),
    step: action('step'),
    exhausted: action('exhausted', saved => saved + 1),
    catch: action('catch', -1),
    done: action('done', saved => saved),
  };
  return [await reacquire(batches, actions, [override, false]), log];
}

const trace = [];
for (const args of scenarios) trace.push([args, await observe(...args)]);
console.log(JSON.stringify(trace));
