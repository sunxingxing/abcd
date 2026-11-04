import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
// Differential oracle for `x = undefined` parameter defaults (es2abc keeps only
// a dead comparison for an unused formal): function length, results for
// omitted, undefined, null and supplied arguments, and a this-capturing method.
const [originalPath, emittedPath] = process.argv.slice(2);
let fresh = 0;
const load = path => import('data:text/javascript;base64,' +
    Buffer.from(`${readFileSync(path, 'utf8')}\n// ${++fresh}`).toString('base64'));
const observe = async path => {
  const m = await load(path), out = [];
  out.push(['lengths', m.second.length, m.only.length, m.Builder.prototype.build.length]);
  for (const args of [[], [1], [1, undefined], [1, null], [1, 2], [1, 2, 3]]) {
    out.push(['second', JSON.stringify(m.second(...args))]);
    out.push(['only', m.only(...args.slice(1))]);
    out.push(['build', JSON.stringify(new m.Builder().build(...args.slice(1)))]);
  }
  return out;
};
const [original, emitted] = [await observe(originalPath), await observe(emittedPath)];
assert.deepEqual(JSON.stringify(emitted), JSON.stringify(original));
console.log(JSON.stringify({cases: original.length}));
