// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
// Differential oracle for object-literal methods inside class members: the
// methods' receivers, captured parameters, results and method properties.
const [originalPath, emittedPath] = process.argv.slice(2);
let fresh = 0;
const load = path => import('data:text/javascript;base64,' +
    Buffer.from(`${readFileSync(path, 'utf8')}\n// ${++fresh}`).toString('base64'));
const observe = async path => {
  const m = await load(path), log = [];
  const cb = (...args) => log.push(args);
  const results = [];
  for (const mode of ['success', 'error', 'both']) {
    const svc = {exec(handlers) {
      const shape = Object.keys(handlers).map(k => [k, typeof handlers[k], handlers[k]?.prototype === undefined]);
      const out = [];
      if (mode !== 'error') out.push(handlers.onSuccess(1));
      if (mode !== 'success') out.push(handlers.onError(new Error('e').message));
      return [shape, out];
    }};
    results.push(m.Service.call(svc, cb));
  }
  const w = new m.Service().wrap(5);
  const chained = w.set(7) === w;
  return {results, log, wrap: [w.get(), chained, typeof w.get, w.get.prototype === undefined, w.set.prototype === undefined]};
};
const [original, emitted] = [await observe(originalPath), await observe(emittedPath)];
assert.deepEqual(emitted, original);
console.log(JSON.stringify({cases: 4}));
