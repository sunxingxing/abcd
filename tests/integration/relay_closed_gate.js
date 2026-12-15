// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

async function observe(run, mode, fail, close) {
  const events = [];
  const failure = {}, closeFailure = {};
  function log(name) {
    events.push(name);
    if (fail === name) throw failure;
  }
  const items = {
    [Symbol.iterator]() {
      let done = false;
      const iterator = {
        next() {
          log('next');
          if (done) return {done};
          done = true;
          return {value: 3, done: false};
        },
        get return() {
          log('lookup');
          if (close === 'absent') return undefined;
          return function () {
            if (this !== iterator) throw new Error('receiver');
            log('close');
            if (close === 'throw') throw closeFailure;
            return {};
          };
        },
      };
      return iterator;
    },
  };
  const actions = {
    initial: 10,
    test() { log('test'); return mode === 'return'; },
    other() { log('other'); return mode === 'break'; },
    async value(item) { log('value'); return item; },
    async step() { log('step'); },
    async after() { log('after'); },
    exhausted(value) { log('exhausted'); return value + 1; },
    cleanup(value) { log('cleanup'); return value * 2; },
    consume(value) { events.push(value); log('consume'); },
    catch(error, saved) {
      if (error !== failure && error !== closeFailure) throw error;
      events.push(error === failure ? 'action failure' : 'close failure');
      return saved;
    },
    done(value) { log('done'); return value; },
  };
  return [await run(items, actions), events];
}

(async () => {
  const rows = [];
  for (const mode of ['return', 'break', 'normal']) {
    for (const close of ['absent', 'normal', 'throw']) {
      for (const fail of [null, 'next', 'test', 'value', 'other', 'step', 'after',
        'lookup', 'close', 'exhausted', 'cleanup', 'consume']) {
        const args = [mode, fail, close];
        rows.push(await observe(globalThis.abcdOracleConstructor, ...args));
      }
    }
  }
  globalThis.abcdOracleTrace = JSON.stringify(rows);
})();
