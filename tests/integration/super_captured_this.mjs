// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
// Differential oracle for super member reads/calls in methods whose closures
// capture `this` (the receiver is read back from a private environment cell):
// super method call receivers, super getter receivers, callbacks, and
// rebinding a method to a different receiver.
const [originalPath, emittedPath] = process.argv.slice(2);
let fresh = 0;
const load = path => import('data:text/javascript;base64,' +
    Buffer.from(`${readFileSync(path, 'utf8')}\n// ${++fresh}`).toString('base64'));
const observe = async path => {
  const m = await load(path), out = [];
  const v = new m.View();
  out.push(['make', v.make('ctx'), v.node, v.log.slice()]);
  v.children = []; v.log.length = 0;
  out.push(['make-empty', v.make(7), v.log.slice()]);
  out.push(['label', v.label, v.log.slice()]);
  out.push(['keyed', v.keyed()]);
  const other = Object.create(m.View.prototype); other.log = []; other.children = [3];
  out.push(['rebound', m.View.prototype.make.call(other, 'o'), other.log]);
  const getter = Object.getOwnPropertyDescriptor(m.View.prototype, 'label').get;
  out.push(['getter-other', getter.call(other)]);
  other.log = [];
  const caught = m.View.prototype.caught;
  const result = caught.call(other, (receiver, prior) => {
    assert.equal(receiver, other);
    receiver.log.push(`callback ${prior}`);
    return 'success';
  });
  const failed = caught.call(other, (receiver, prior) => {
    assert.equal(receiver, other);
    receiver.log.push(`throw ${prior}`);
    throw new Error('failed');
  });
  out.push(['caught', result, failed, other.log]);
  try { m.View.prototype.make.call({}, 1); } catch (e) { out.push(['bad', e.constructor.name]); }
  return out;
};
const [original, emitted] = [await observe(originalPath), await observe(emittedPath)];
assert.deepEqual(JSON.stringify(emitted), JSON.stringify(original));
console.log(JSON.stringify({cases: original.length}));
