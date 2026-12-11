// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {pathToFileURL} from 'node:url';

const [variant, emittedPath] = process.argv.slice(2);
assert.ok(['writable-capture', 'writable-update'].includes(variant));
const withUpdate = variant === 'writable-update';
const hole = Object.freeze({});

function reference(input, renderer, observe, fault) {
  // Keep the saved value distinct from the mutable cell of that activation.
  let incoming = {value: hole};
  for (let i = 0; i < input.length; i = withUpdate ? renderer.advance(i) : i + 1) {
    const item = input[i];
    const cell = fault === 'shared' ? incoming : {value: incoming.value};
    const read = () => observe(item,
      cell.value === hole ? (class value extends value {}) : cell.value);
    const write = next => {
      if (cell.value === hole) { value; let value; }
      cell.value = next;
      return cell.value;
    };
    renderer.keep(read, write);
    cell.value = renderer.load(item);
    observe(item, cell.value);
    incoming = fault ? cell : {value: cell.value};
  }
}

const items = [0, 1, 2, 3].map(i => Object.freeze({item: i}));
const loads = items.map((_, i) => Object.freeze({load: i}));
const writes = items.map((_, i) => Object.freeze({write: i}));
const failure = Object.freeze({failure: true});
const known = new Map([['load', loads], ['write', writes], ['item', items]].flatMap(
  ([kind, values]) => values.map((value, index) => [value, [kind, index]])));
function encode(value) {
  if (value === undefined || known.has(value)) return known.get(value);
  assert.fail('unexpected value identity');
}
function trace(fn, mode, n, failAt, emptyValue, failDuring) {
  const log = [], callbacks = [];
  let round = -1;
  const out = run => {
    try { return ['return', encode(run())]; }
    catch (error) {
      if (error instanceof ReferenceError) return ['tdz'];
      assert.equal(error, failure);
      return ['throw', error];
    }
  };
  const renderer = {
    get advance() {
      log.push(['get advance']);
      return function (index) {
        assert.equal(this, renderer);
        log.push(['advance', index]);
        if (mode & 16) log.push(['write-during-update', out(() => callbacks[round].write(writes[round]))]);
        if (round === failAt && failDuring === 'advance') throw failure;
        return index + 1;
      };
    },
    get keep() {
      log.push(['get keep']);
      return function (read, write) {
        assert.equal(this, renderer);
        ++round;
        callbacks.push({read, write});
        log.push(['keep', round]);
        if (mode & 1) log.push(['early-read', out(read)]);
        if ((mode & 2) && round > 0) {
          log.push(['write-old', out(() => callbacks[round - 1].write(writes[round]))]);
          log.push(['read-current', out(read)]);
          log.push(['read-old', out(callbacks[round - 1].read)]);
        }
        if (mode & 4) log.push(['early-write', out(() => write(writes[round]))]);
        if (round === failAt && failDuring === 'keep') throw failure;
      };
    },
    get load() {
      log.push(['get load']);
      return function (item) {
        assert.equal(this, renderer);
        log.push(['load', encode(item)]);
        if (mode & 8) log.push(['during-load', out(callbacks[round].read)]);
        if (round === failAt && failDuring === 'load') throw failure;
        return emptyValue ? undefined : loads[round];
      };
    },
  };
  const observe = (item, value) => {
    log.push(['observe', encode(item), encode(value)]);
    return value;
  };
  const result = out(() => fn(items.slice(0, n), renderer, observe));
  for (let i = callbacks.length - 1; i >= 0; --i) {
    log.push(['delayed-read', i, out(callbacks[i].read)]);
    log.push(['delayed-write', i, out(() => callbacks[i].write(writes[i]))]);
  }
  for (const entry of callbacks) log.push(['final', out(entry.read)]);
  return {result, log};
}
const witness = trace(reference, 3, 2, -1, false, 'keep').log;
assert.deepEqual(witness.filter(entry => entry[0] === 'read-current'),
  [['read-current', ['return', ['load', 0]]]]);
assert.deepEqual(witness.filter(entry => entry[0] === 'read-old'),
  [['read-old', ['return', ['write', 1]]]]);
const aliased = (items, renderer, observe) => reference(items, renderer, observe, 'shared');
assert.notDeepEqual(trace(aliased, 3, 2, -1, false, 'keep'), trace(reference, 3, 2, -1, false, 'keep'));
let mutantsDetected = 1;
if (withUpdate) {
  const delayed = (items, renderer, observe) => reference(items, renderer, observe, 'late');
  const input = [17, 2, -1, false, 'advance'];
  const expected = trace(reference, ...input);
  assert.deepEqual(expected.log.filter(entry => entry[0] === 'early-read'),
    [['early-read', ['tdz']], ['early-read', ['return', ['load', 0]]]]);
  assert.notDeepEqual(trace(delayed, ...input), expected);
  ++mutantsDetected;
}

const emitted = emittedPath ? (await import(pathToFileURL(emittedPath))).collect : undefined;
if (emittedPath) assert.equal(typeof emitted, 'function');
let cases = 0;
if (emitted) {
  const flags = withUpdate ? 32 : 16;
  const failureSites = withUpdate ? ['keep', 'load', 'advance'] : ['keep', 'load'];
  for (let mode = 0; mode < flags; ++mode) for (const n of [0, 1, 2, 4])
    for (const failAt of [-1, 0, 1, 3]) for (const emptyValue of [false, true])
      for (const failDuring of failureSites) {
        const input = [mode, n, failAt, emptyValue, failDuring];
        assert.deepEqual(trace(emitted, ...input), trace(reference, ...input), JSON.stringify(input));
        ++cases;
      }
}
console.log(JSON.stringify({cases, mutantsDetected}));
