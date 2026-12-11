// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {readFile} from 'node:fs/promises';
import {pathToFileURL} from 'node:url';

const [pairedSource, emittedPath] = process.argv.slice(2);
const hole = Symbol();

function reference(items, renderer, observe) {
  // The pinned ABC copies the completed slot to the next lexical generation.
  // The paired source only shares this behavior on the first iteration.
  let pending = hole;
  for (const item of items) {
    let result = pending;
    const tag = observe('tag', item);
    renderer.setOnFinish(() => {
      if (result === hole) throw new ReferenceError('result');
      return observe('finish', item, result, tag);
    });
    result = renderer.load(item);
    observe('iteration', item, result);
    pending = result;
  }
}

function trace(collect, early, count, reject) {
  const log = [], callbacks = [];
  const failure = {};
  const observe = (...values) => {
    log.push(values);
    return values[0] === 'tag' ? `tag:${values[1]}` : undefined;
  };
  const probe = (when, callback) => {
    try {
      callback();
    } catch (error) {
      log.push([when, error.name, error.message.includes('result')]);
    }
  };
  const renderer = {
    setOnFinish(callback) {
      callbacks.push(callback);
      if (early) probe('reentrant', callback);
    },
    load(item) {
      log.push(['load', item]);
      if (item === reject) throw failure;
      return item % 2 === 0 ? undefined : item * 7;
    },
  };
  try {
    collect(Array.from({length: count}, (_, index) => index), renderer, observe);
  } catch (error) {
    log.push(['collect', error === failure ? 'failure' : error.name]);
  }
  for (const callback of callbacks) probe('delayed', callback);
  return log;
}

const paired = await import('data:text/javascript;base64,' + (await readFile(pairedSource)).toString('base64'));
const {collect} = await import(pathToFileURL(emittedPath));
assert.deepEqual(trace(paired.collect, true, 1, -1), trace(reference, true, 1, -1));
assert.notDeepEqual(trace(paired.collect, true, 2, -1), trace(reference, true, 2, -1));
let cases = 0;
for (const early of [false, true])
  for (const count of [0, 1, 2, 3])
    for (const reject of [-1, 0, 1]) {
      assert.deepEqual(trace(collect, early, count, reject), trace(reference, early, count, reject));
      ++cases;
    }
console.log(JSON.stringify({cases}));
