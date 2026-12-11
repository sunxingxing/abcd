// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
// Differential oracle for `??` whose left operand is a conditional, used as a
// call argument. Callee reads, conditional arms and the call are logged in order.
const [originalPath, emittedPath] = process.argv.slice(2);
let fresh = 0;
const load = path => import('data:text/javascript;base64,' +
    Buffer.from(`${readFileSync(path, 'utf8')}\n// ${++fresh}`).toString('base64'));
const values = [null, undefined, 0, '', 'v'];
const observe = async path => {
  const mod = await load(path);
  const out = [];
  for (const c of [true, false, 0, 'x']) for (const a of values) for (const b of values) for (const fail of [false, true]) {
    const log = [];
    const receiver = {get m() { log.push('get m'); return (...args) => { log.push(['call', args]); if (fail) throw new Error('call'); return 'r'; }; }};
    const source = v => ({get x() { log.push('x'); return v; }, get y() { log.push('y'); return v; }});
    const run = (name, ...args) => {
      let result;
      try { result = ['value', mod[name](...args)]; } catch (e) { result = ['throw', e.message]; }
      out.push([name, c, a, b, fail, result, log.splice(0)]);
    };
    run('direct', receiver, c, a, b);
    run('readArms', receiver, c, source(a), source(b));
    run('callArm', receiver, c, () => { log.push('arm'); return a; });
    run('nestedCall', receiver, v => { log.push(['g', v]); return v; }, c, a, b);
    run('plain', c, a, b);
  }
  return out;
};
const [original, emitted] = [await observe(originalPath), await observe(emittedPath)];
assert.equal(JSON.stringify(emitted), JSON.stringify(original));
console.log(JSON.stringify({cases: original.length}));
