const resume = globalThis.abcdOracleConstructor;

async function run() {
  const trace = [];
  for (const choose of [false, true]) {
    const cases = [];
    for (const method of ['next', 'throw', 'return'])
      for (const cleanup of ['ok', 'first', 'every']) cases.push({method, cleanup});
    for (const tail of ['throw', 'fulfill', 'reject', 'reject-object'])
      cases.push({method: 'next', cleanup: 'ok', tail});
    cases.push({method: 'return', cleanup: 'ok', input: 'fulfill'},
      {method: 'return', cleanup: 'ok', input: 'reject'},
      {method: 'next', cleanup: 'ok', operand: 'reject'});

    for (const test of cases) {
      const log = [];
      const reason = Object.defineProperty({kind: 'rejection'}, 'then', {
        get() { log.push('reason.then'); return resolve => resolve('assimilated'); }
      });
      const operand = name => () => {
        log.push(name);
        return test.operand === 'reject' ? Promise.reject('operand') : 'yielded';
      };
      let cleanups = 0;
      const iterator = resume(choose, operand('left'), operand('right'), input => {
        log.push(['tail', input]);
        switch (test.tail) {
          case 'throw': throw 'tail';
          case 'fulfill': return Promise.resolve('tail fulfillment');
          case 'reject': return Promise.reject('tail rejection');
          case 'reject-object': return Promise.reject(reason);
          default: return 'tail result';
        }
      }, () => {
        log.push('cleanup');
        ++cleanups;
        if (test.cleanup === 'every' || (test.cleanup === 'first' && cleanups === 1))
          throw 'cleanup ' + cleanups;
      });
      let first, outcome, sameReason = false;
      try {
        first = await iterator.next();
        const input = test.input === 'fulfill' ? Promise.resolve('return fulfillment')
          : test.input === 'reject' ? Promise.reject('return rejection') : 'argument';
        const result = await iterator[test.method](input);
        outcome = {result};
        sameReason = result.value === reason;
      } catch (error) {
        outcome = {error};
        sameReason = error === reason;
      }
      trace.push({choose, test, log, first, outcome, sameReason, closed: (await iterator.next()).done});
    }
  }
  globalThis.abcdOracleTrace = JSON.stringify(trace);
}

run();
