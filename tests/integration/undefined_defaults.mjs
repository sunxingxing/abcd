import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
// Differential oracle for `x = undefined` parameter defaults (es2abc keeps only
// a dead comparison for an unused formal): function length, results for
// omitted, undefined, null and supplied arguments, and captures before and
// after the dead default. A live effectful default and a body-only comparison
// keep different ABI and execution behaviors.
const [originalPath, emittedPath] = process.argv.slice(2);
let fresh = 0;
const load = path => import('data:text/javascript;base64,' +
    Buffer.from(`${readFileSync(path, 'utf8')}\n// ${++fresh}`).toString('base64'));
const observe = async path => {
  const m = await load(path), out = [];
  const lengths = [m.second, m.only, m.Builder.prototype.build, m.captureTail,
    m.captureBoth, m.Captured.prototype.method, m.comparison, m.effectful,
    m.capturedRest].map(fn => fn.length);
  out.push(['lengths', ...lengths]);
  for (const args of [[], [1], [1, undefined], [1, null], [1, 2], [1, 2, 3]]) {
    out.push(['second', JSON.stringify(m.second(...args))]);
    out.push(['only', m.only(...args.slice(1))]);
    out.push(['build', JSON.stringify(new m.Builder().build(...args.slice(1)))]);
    out.push(['closures', m.captureTail(...args)(), m.captureBoth(...args)(),
      new m.Captured('receiver').method(...args)(), m.comparison(...args)(),
      m.capturedRest(...args)()]);
    const trace = [];
    const call = () => { trace.push('call'); return 'default'; };
    out.push(['effectful', m.effectful(call, ...args.slice(1))(), trace]);
  }
  const thrown = Symbol('default');
  let observed;
  try { m.effectful(() => { throw thrown; }, undefined, null); } catch (error) {
    observed = error === thrown;
  }
  out.push(['exception before closure', observed]);
  return out;
};
const [original, emitted] = [await observe(originalPath), await observe(emittedPath)];
assert.deepEqual(emitted, original);
console.log(JSON.stringify({cases: original.length}));
