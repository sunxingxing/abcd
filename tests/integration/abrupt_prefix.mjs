import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
// Differential oracle for nested ifs whose inner abrupt branches lie between an
// outer test and a later test sharing its false target, plus genuine &&
// decisions (also with a selected operand) and loop break/continue forms:
// results, evaluation order of every condition read and call.
const [originalPath, emittedPath] = process.argv.slice(2);
let fresh = 0;
const load = path => import('data:text/javascript;base64,' +
    Buffer.from(`${readFileSync(path, 'utf8')}\n// ${++fresh}`).toString('base64'));
const observe = async path => {
  const m = await load(path), out = [], log = [];
  const traced = fields => new Proxy(fields, {
    get(target, key) { if (typeof key === 'string') log.push(`get ${key}`); return target[key]; },
    set(target, key, value) { log.push(`set ${String(key)}`); target[key] = value; return true; }
  });
  const run = (label, f) => {
    log.length = 0; let result;
    try { result = f(); } catch (e) { result = ['throw', e.constructor.name]; }
    out.push([label, result, log.slice()]);
  };
  const eq = (a, b) => { log.push(`eq ${a}`); return typeof b === 'string' && a.toLowerCase() === b.toLowerCase(); };
  for (const v of [true, false, 1, 0, '', 'TRUE', 'False', 'x', null, undefined, {}])
    run('toBool', () => m.toBool(v, eq));
  for (const s of [0, 1]) for (const n of [0, 1]) for (const r of [false, true])
    run('guard', () => m.guard(traced({s, n}), v => { log.push('g'); return r; }));
  for (const a of [0, 1]) for (const b of [0, 1]) for (const c of [0, 1]) for (const d of [0, 1])
    run('chain', () => m.chain(traced({a, b, c, d})));
  for (const s of [0, 3, 6]) for (const n of [0, 1]) for (const every of [1, 2, 3])
    run('loop', () => { let k = 0; return m.loop(traced({s, n}), v => { log.push('g'); return ++k % every === 0; }); });
  return out;
};
const [original, emitted] = [await observe(originalPath), await observe(emittedPath)];
assert.deepEqual(JSON.stringify(emitted), JSON.stringify(original));
console.log(JSON.stringify({cases: original.length}));
