// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdirSync, mkdtempSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';

const [native, oracle, retainedDirectory] = process.argv.slice(2);
const emit = role => execFileSync(native, [role], {encoding: 'utf8', timeout: 30000});
const hole = emit('hole'), guard = emit('guard'), failure = emit('throw');
const read = emit('read'), write = emit('write'), load = emit('load');

// Only the surrounding activation and application call locations belong to
// this test. The expressions and lexical target syntax come from the printer.
const source = withUpdate => `
export function collect(input, renderer, observe) {
  let carried;
  for (let i = 0; i < input.length; ${withUpdate ? 'i = renderer.advance(i)' : '++i'}) {
    const item = input[i];
    let state = carried;
    renderer.keep(() => observe(item, ${guard}), next => {
      if (${hole}) ${failure};
      return ${write};
    });
    ${load};
    observe(item, ${read});
    carried = state;
  }
}
`;

const directory = retainedDirectory ?? mkdtempSync(join(tmpdir(), 'abcd-carried-slot-'));
if (retainedDirectory) mkdirSync(directory, {recursive: true});
try {
  for (const variant of ['writable-capture', 'writable-update']) {
    const js = join(directory, variant + '.mjs');
    writeFileSync(js, source(variant === 'writable-update'));
    execFileSync(process.execPath, ['--check', js], {timeout: 30000});
    const evidence = execFileSync(process.execPath, [oracle, variant, js], {encoding: 'utf8', timeout: 30000});
    const report = JSON.parse(evidence);
    assert.ok(report.cases >= 1024 && report.mutantsDetected >= 1);
    console.log(JSON.stringify({variant, ...report}));
  }
} finally {
  if (!retainedDirectory) rmSync(directory, {recursive: true, force: true});
}

// Own-data creation and reads stay intrinsic under prototype pollution.
// The assignment result is the exact payload, including real undefined.
const replace = Function('next', `let state; return ${write};`);
const payload = Symbol('payload');
let accessed = 0;
let observed, undefinedValue;
Object.defineProperty(Array.prototype, '0', {
  configurable: true,
  get() { ++accessed; throw new Error('unexpected inherited read'); },
  set() { ++accessed; throw new Error('unexpected inherited write'); },
});
try {
  observed = replace(payload);
  undefinedValue = replace(undefined);
} finally {
  delete Array.prototype[0];
}
assert.equal(observed, payload);
assert.equal(undefinedValue, undefined);
assert.equal(accessed, 0);

// A carried value can be the callee of an originally bare call. The printer
// must keep its value-call form instead of making the private box its receiver.
const call = Function('seed', `let state = [seed]; return ${emit('call')};`);
assert.equal(call(function () { 'use strict'; return this; }), undefined);

// The placeholder stands for an arbitrary RHS. A syntactically anonymous
// function retains its name when written as an array element.
const anonymous = write.replace(/\bnext\b/, 'function () {}');
assert.notEqual(anonymous, write);
assert.equal(Function(`let state; return ${anonymous};`)().name, '');
