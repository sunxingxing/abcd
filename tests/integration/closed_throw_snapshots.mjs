// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {pathToFileURL} from 'node:url';

const {run} = await import(pathToFileURL(process.argv[2]));
function observe(run, stop, choose, fail) {
  const events = [];
  const values = ['initial', 'exhausted', 'cleaned', 'payload'].map(name => ({name}));
  const [initial, exhausted, cleaned, payload] = values;
  const failure = {};
  const identify = value => {
    assert.equal(values.includes(value), true);
    return value.name;
  };
  const event = where => {
    events.push(where);
    if (fail === where) throw failure;
  };
  let next = 0;
  const iterator = {
    next() {
      assert.equal(this, iterator);
      event('next');
      return next < 3 ? {value: next++, done: false} : {done: true};
    },
    get return() {
      assert.equal(this, iterator);
      event('close lookup');
      return function () {
        assert.equal(this, iterator);
        event('close');
        return {};
      };
    },
  };
  const actions = {
    initial,
    test(item) { assert.equal(this, actions); event('test'); return stop === item; },
    value(item) { event('payload'); assert.equal(item, stop); return payload; },
    exhausted() { event('exhausted'); return exhausted; },
    choice() { event('choose'); return choose; },
    cleanup(value) { event('cleanup'); events.push(identify(value)); return cleaned; },
    consume(value) { event('consume'); assert.equal(value, cleaned); },
    catch(error, saved) {
      events.push(error === failure ? 'catch original' : 'catch ordinary: ' + String(error));
      return saved;
    },
    done(saved) { event('done'); return saved; },
  };
  const iterable = {[Symbol.iterator]: () => iterator};
  try {
    return {value: identify(run(iterable, actions)), events};
  } catch (error) {
    return {value: error === failure ? 'propagated failure' : 'unexpected: ' + String(error), events};
  }
}

const observations = [];
for (const stop of [0, 2, 3]) for (const branch of [false, true]) {
  for (const fail of [null, 'next', 'test', 'payload', 'close lookup', 'close',
    'exhausted', 'choose', 'cleanup', 'consume', 'done'])
    observations.push({stop, branch, fail, result: observe(run, stop, branch, fail)});
}
console.log(JSON.stringify(observations));
