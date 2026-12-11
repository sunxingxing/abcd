// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFile} from 'node:fs/promises';
import {pathToFileURL} from 'node:url';
const original = await import('data:text/javascript;base64,' + Buffer.from(await readFile(process.argv[2])).toString('base64'));
const emitted = await import(pathToFileURL(process.argv[3]));
let cases = 0;
const kind = process.argv[4];
const names = Object.keys(original).sort();
assert.deepEqual(Object.keys(emitted).sort(), names);
async function run(fn, name, n, reject, failAt) {
  const log = [], groups = [], identities = new WeakMap();
  const token = {}, failure = new Error('user callback');
  let next = 0, calls = 0;
  const headerUpdate = kind === 'header-update';
  const mutable = name === 'body' || name === 'factory' || headerUpdate;
  const encode = value => {
    if(value === token) return ['token'];
    if(value === failure) return ['user-error', failure.message];
    if(value === undefined) return ['undefined'];
    if(value !== null && (typeof value === 'object' || typeof value === 'function')) {
      if(!identities.has(value)) identities.set(value, ++next);
      return ['object', identities.get(value), value instanceof Number ? Number(value) : null];
    }
    return typeof value === 'number' && Number.isNaN(value) ? ['NaN'] : value;
  };
  const inspect = group => group.map((f,i) => {
    if (mutable && i === 1) return ['writer'];
    try { return encode(f()); }
    catch (error) {
      if (kind === 'mixed' && error instanceof ReferenceError) return ['tdz'];
      throw error;
    }
  });
  const keep = (...group) => {
    ++calls;
    if(mutable && !headerUpdate && groups.length) {
      const old = groups.at(-1);
      log.push(['old-write', encode(old[1](10)), encode(old[2]())]);
    }
    groups.push(group);
    log.push(['keep', calls, inspect(group)]);
    if(calls === failAt) throw failure;
  };
  const wait = {then(yes,no) {
    log.push(['suspend', groups.map(inspect)]);
    queueMicrotask(() => {
      log.push(['resume', groups.map(inspect)]);
      if(reject) no(failure); else yes(token);
    });
  }};
  let outcome;
  try {
    let value;
    if(kind === 'fresh') {
      const input = name === 'values' ? Array.from({length:n},(_,i)=>i) :
        name === 'keys' ? Object.fromEntries(Array.from({length:n},(_,i)=>['k'+i,i])) : n;
      value = await fn(input, keep);
    } else if(name === 'factory') {
      const create = i => {
        log.push(['create', i, groups.map(inspect)]);
        if(groups.length) log.push(['during-init', encode(groups.at(-1)[1](3))]);
        if(i === 1) return undefined;
        if(i === 3) return null;
        if(i === 4) return false;
        return i === 2 && groups.length ? groups[0][0]() : Object(i);
      };
      value = await fn(n,keep,create,wait);
    } else if(headerUpdate) {
      const touch = () => {
        const [read, write] = groups.at(-1);
        log.push(['touch', encode(read())]);
        log.push(['old-write', encode(write(100)), encode(read())]);
        if(reject) throw failure;
      };
      const step = i => {
        log.push(['step', encode(i)]);
        return i + 1;
      };
      value = await fn(n, keep, touch, step);
    } else value = await fn(n,keep,wait);
    outcome = ['return', encode(value)];
  } catch(error) {
    outcome = error === failure ? ['throw-user', error.message] :
      error instanceof Error ? ['throw', error.constructor.name] : ['throw-value', encode(error)];
  }
  log.push(['after',groups.map(inspect)]);
  if(mutable) {
    for(const group of groups) if(group.length > 1) {
      const read = headerUpdate ? group[0] : group[2];
      log.push(['late-write', encode(group[1](100)), encode(read())]);
    }
    log.push(['final',groups.map(inspect)]);
  }
  return [outcome, log];
}
for(const name of names) for(const n of [0,1,2,3,5]) for(const reject of [false,true]) for(const failAt of [-1,1,2]) {
  assert.deepEqual(await run(emitted[name],name,n,reject,failAt), await run(original[name],name,n,reject,failAt), `${name} n=${n} reject=${reject} failAt=${failAt}`);
  ++cases;
}
if(kind === 'header-update') {
  const [, log] = await run(emitted.advance, 'advance', 3, false, -1);
  assert.deepEqual(log.filter(event => event[0] === 'step'), [['step', 0], ['step', 1], ['step', 2]]);
  assert.deepEqual(log.filter(event => event[0] === 'old-write'),
    Array.from({length: 3}, () => ['old-write', 100, 100]));
}
console.log(JSON.stringify({cases}));
