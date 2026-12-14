// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {pathToFileURL} from 'node:url';

const [original, emitted] = await Promise.all(process.argv.slice(2).map(path => import(pathToFileURL(path))));
const fault = Symbol('original failure');
const closeFault = Symbol('close failure');

function trace(run, count, failure, invalidBase, closeResult) {
    const events = [];
    const hit = (event, value) => {
        events.push(event);
        if (event === failure) throw fault;
        return value;
    };
    const target = {};
    const out = new Proxy(target, {
        set(object, key, value, receiver) {
            assert.equal(receiver, out);
            hit(`set ${key}`);
            object[key] = value;
            return true;
        },
    });
    const keys = ['a', 'b', 'c'].map(key => ({[Symbol.toPrimitive]() { return hit(`key ${key}`, key); }}));
    const first = keys[0];
    keys[0] = Object.assign(() => hit('call key', first), first);
    const xs = {
        [Symbol.iterator]() {
            hit('acquire');
            let index = 0;
            return {
                get next() {
                    hit('get next');
                    const self = this;
                    return function () {
                        assert.equal(this, self);
                        const at = index++;
                        hit(`next ${at}`);
                        return {
                            get done() { return hit(`done ${at}`, at >= count); },
                            get value() { return hit(`value ${at}`, 9 + at); },
                        };
                    };
                },
                get return() {
                    hit('get return');
                    const self = this;
                    if (closeResult === 'absent') return undefined;
                    if (closeResult === 'lookup error') throw closeFault;
                    return function () {
                        assert.equal(this, self);
                        hit('return');
                        if (closeResult === 'call error') throw closeFault;
                        return closeResult === 'primitive' ? 0 : {};
                    };
                },
            };
        },
    };
    let outcome;
    try {
        const returned = run(xs, invalidBase ? null : out, ...keys);
        outcome = returned === out ? 'original' : returned === keys[1] ? 'rebound' : 'unexpected';
    }
    catch (error) { outcome = error instanceof TypeError ? 'TypeError' : error; }
    assert.notEqual(outcome, 'unexpected');
    return {outcome, target, events, rebound: [keys[1].b, keys[1].c]};
}

let cases = 0;
for (const count of [0, 1, 3, 5]) for (const invalidBase of [false, true]) {
    for (const failure of [undefined, 'call key', 'acquire', 'get next', 'next 0', 'done 0', 'value 0', 'next 1',
        'done 1', 'value 1', 'key a', 'key b', 'key c', 'set a', 'set b', 'set c', 'get return', 'return']) {
        for (const closeResult of ['object', 'primitive', 'absent', 'lookup error', 'call error']) {
            const args = [count, failure, invalidBase, closeResult];
            assert.deepEqual(trace(emitted.run, ...args), trace(original.run, ...args));
            cases++;
        }
    }
}
console.log(JSON.stringify({cases}));
