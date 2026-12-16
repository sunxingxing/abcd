// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

async function observeSteps(run, stop, fault) {
  const events = [], failure = {};
  function event(name) {
    events.push(name);
    if (name === fault) throw failure;
  }
  const sequence = name => ({
    [Symbol.iterator]() {
      event(name + ' iterator');
      let done = false;
      return {
        next() {
          event(name + ' next');
          if (done) return {done};
          done = true;
          return {done: false, get value() { event(name + ' value'); return 1; }};
        },
        return() { event(name + ' close'); return {}; },
      };
    },
  });
  const value = await run(sequence('outer'), sequence('inner'), {
    initial: 'initial', test: () => stop, value: () => 'returned',
    exhausted: () => 'exhausted',
    cleanup(saved) { event('cleanup'); return 'cleaned ' + saved; },
    consume() { event('consume'); },
    catch(error, saved) { if (error !== failure) throw error; return 'caught ' + saved; },
    done: saved => saved,
  });
  return {events, value};
}

globalThis.abcdOraclePromise = (async () => {
  const rows = [];
  for (const stop of [false, true]) for (const fault of ['', 'outer next', 'outer close',
      'cleanup', 'inner iterator', 'inner next', 'inner value', 'consume']) {
    rows.push(await observeSteps(globalThis.abcdOracleConstructor, stop, fault));
  }
  globalThis.abcdOracleTrace = JSON.stringify(rows);
})();
