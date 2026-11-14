import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
const load = path => import('data:text/javascript;base64,' + readFileSync(path).toString('base64'));
const values = [undefined, null, false, -0, NaN, 9n, 'text', Symbol('value'), {}, new Proxy({}, {})];
let cases = 0;
for (const path of process.argv.slice(2)) {
  const api = await load(path);
  for (const [factory, synchronous] of [[api.make, true], [api.makeAsync, false]]) {
    const initial = api.leaf;
    const first = factory(), second = factory();
    assert.notEqual(first.read, second.read);
    assert.equal(first.read.name, 'read');
    assert.equal(first.read.length, 1);
    assert.throws(() => new first.read(), TypeError);
    for (const value of values) {
      const result = first.read(value);
      assert.equal(result instanceof Promise, !synchronous);
      assert.ok(Object.is(await result, value));
      assert.ok(Object.is(await first.read.call(null, value), value));
      cases += 2;
    }
    cases += 4;
    const replacementResult = {};
    api.replace(function (input) {
      assert.equal(this, undefined);
      assert.equal(input, first);
      return replacementResult;
    });
    assert.equal(await first.read(first), replacementResult);
    assert.equal(await second.read(first), replacementResult);
    const fault = {};
    api.replace(() => { throw fault; });
    const isFault = value => value === fault;
    if (synchronous) assert.throws(() => first.read(), isFault);
    else await assert.rejects(first.read(), isFault);
    api.replace(initial);
    cases += 3;
  }
}
console.log(JSON.stringify({cases, decompiled: !!process.argv[3]}));
