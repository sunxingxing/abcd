import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';

const invoke = Reflect.apply;
const units = execFileSync(process.argv[2], ['--hosted-call'], {encoding: 'utf8'})
  .trim().split('\n').map(line => JSON.parse(line));
assert.equal(units.length, 3);

const receiver = {name: 'receiver'};
const completion = {};
const hostile = () => { assert.fail('unexpected lookup or re-read'); };
let cases = 0;
for (const {source, saved} of units) {
  const run = Function('arkCallReceiver', `return class Fixture { ${source} };`)(invoke).prototype.run;
  for (const fault of [null, 'callee', 'noncallable', ...(saved ? ['getter', 'intervening'] : [])]) {
    const tokens = [completion, undefined, false];
    for (const token of tokens) {
      const events = [];
      const method = new Proxy(function () {}, {
        apply(_target, rawReceiver, args) {
          events.push(['invoke', rawReceiver, args]);
          if (fault === 'callee') throw token;
          return token;
        },
      });
      Object.defineProperties(method, {
        call: {get: hostile},
        apply: {get: hostile},
      });
      const holder = function () {
        events.push(['intervening', this]);
        Object.defineProperty(holder, 'run', {get: hostile});
        if (fault === 'intervening') throw token;
      };
      Object.defineProperty(holder, 'run', {configurable: true, get() {
        events.push(['getter', this]);
        if (fault === 'getter') throw token;
        return fault === 'noncallable' ? 42 : method;
      }});

      let actual;
      try {
        Reflect.apply = hostile;
        actual = invoke(run, receiver, [saved ? holder : fault === 'noncallable' ? 42 : method]);
      } finally {
        Reflect.apply = invoke;
      }
      if (fault === 'noncallable') assert(actual instanceof TypeError);
      else assert.equal(actual, token);
      const expected = [];
      if (saved) {
        expected.push(['getter', holder]);
        if (fault !== 'getter') expected.push(['intervening', undefined]);
      }
      if (fault === null || fault === 'callee') expected.push(['invoke', receiver, saved ? [holder, receiver] : []]);
      assert.deepEqual(events, expected);
      cases++;
    }
  }
}
console.log(`${cases} hosted receiver call cases`);
