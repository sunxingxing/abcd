// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

// Run as a script with the same exported generator in Ark and Node.
(() => {
  const rows = [];
  for (const first of ['next', 'return', 'throw']) {
    for (const second of ['next', 'return', 'throw']) {
      for (const fault of ['none', 'lookup', 'call', 'primitive', 'absent', 'save']) {
        const events = [];
        let position = 0;
        const iterator = {
          next() { return {value: ++position, done: position > 2}; },
          get return() {
            events.push('lookup');
            if (fault === 'lookup') throw fault;
            if (fault === 'absent') return undefined;
            return function(...args) {
              events.push(['close', this === iterator, args]);
              if (fault === 'call') throw fault;
              return fault === 'primitive' ? 1 : {done: true, value: 8};
            };
          },
        };
        const iterable = {[Symbol.iterator]() { events.push('open'); return iterator; }};
        const probe = {
          offer(value) { return value; },
          delegate() { return iterable; },
          save(value) { events.push(['save', value]); if (fault === 'save') throw fault; },
        };
        const cursor = globalThis.abcdOracleConstructor(probe, {}, iterable);
        for (const step of ['next', first, second, 'next', 'next', 'next']) {
          try {
            const result = cursor[step](step);
            events.push([result.done, result.value]);
          } catch (error) {
            events.push(['caught', error.name || error]);
          }
        }
        rows.push(events);
      }
    }
  }
  globalThis.abcdOracleTrace = JSON.stringify(rows);
})();
