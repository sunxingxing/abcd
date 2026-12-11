// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {pathToFileURL} from 'node:url';

const [original, emitted] = await Promise.all(process.argv.slice(2).map(path => import(pathToFileURL(path))));
const failure = Symbol('iterator hook threw');

function trace(run, key, length, count, fault) {
    const events = [];
    const event = name => {
        events.push(name);
        if (name === fault) throw failure;
    };
    const iterable = {
        get length() { event('length'); return length; },
        [Symbol.iterator]() {
            event('iterator');
            let at = 0;
            return {
                get next() {
                    event('get next');
                    const iterator = this;
                    return function () {
                        assert.equal(this, iterator);
                        const index = at++;
                        event(`next ${index}`);
                        return {
                            get done() { event(`done ${index}`); return index >= count; },
                            get value() { event(`value ${index}`); return index + 7; },
                        };
                    };
                },
                get return() {
                    event('get return');
                    const iterator = this;
                    return function () { assert.equal(this, iterator); event('return'); return {}; };
                },
            };
        },
    };
    let outcome;
    try { outcome = run(iterable, {}, key); }
    catch (error) { assert.equal(error, failure); outcome = error; }
    return [outcome, events];
}

let cases = 0;
for (const key of [0, 1, 2]) for (const length of [0, 2, 4]) for (const count of [0, 1, 3, 4]) {
    for (const fault of [undefined, 'length', 'iterator', 'get next', 'next 0', 'done 1', 'value 1', 'get return', 'return']) {
        assert.deepEqual(trace(emitted.run, key, length, count, fault), trace(original.run, key, length, count, fault));
        cases++;
    }
}
console.log(JSON.stringify({cases}));
