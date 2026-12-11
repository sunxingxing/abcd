// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {copyFileSync, mkdtempSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [source, emitted, kind] = process.argv.slice(2);
const directories = [];
const dependency = `
import {run} from './entry.mjs';
export const events = [];
export const early = run({ get method() { events.push('get method'); return () => {}; } }, null,
    { read() { events.push('unexpected argument'); } }, {}).name;
export let convert;
export function set(value) { convert = value; }
`;
async function load(path) {
    const dir = mkdtempSync(join(tmpdir(), 'abcd-nested-callees-'));
    directories.push(dir);
    const entry = join(dir, 'entry.mjs');
    copyFileSync(path, entry);
    let set = () => {};
    if (kind === 'module') {
        const code = join(dir, 'dependency.mjs');
        writeFileSync(code, dependency);
        // Start with the dependency so the compiled entry is fully evaluated
        // while the imported convert binding is still in its TDZ.
        const dep = await import(pathToFileURL(code));
        assert.equal(dep.early, 'ReferenceError');
        assert.deepEqual(dep.events, ['get method']);
        set = dep.set;
    }
    return {run: (await import(pathToFileURL(entry))).run, set};
}

const fault = Symbol('fault');
function trace({run, set}, value, fail, nonCallable, choose) {
    const effects = [];
    function observe(event, result) {
        effects.push(event);
        if (event === fail) throw fault;
        return result;
    }
    const base = {
        get method() {
            Object.defineProperty(lookup, 'converter', {
                get() {
                    return observe('get late converter', function (input) {
                        assert.equal(this, kind === 'late_member' ? lookup : undefined);
                        assert.equal(input, value ?? '');
                        return observe('call late converter', 24);
                    });
                },
            });
            return observe('get method', function (number) {
                assert.equal(this, base);
                return observe('call method', number);
            });
        },
    };
    const lookup = {
        get converter() { return observe('get converter', convert); },
        get read() {
            return observe('get read', function (input, key) {
                assert.equal(this, lookup);
                assert.equal(input, value);
                assert.equal(key, 'a');
                Object.defineProperty(base, 'method', {value: () => observe('late method')});
                set(() => observe('late callee'));
                return observe('call read', value);
            });
        },
    };
    const unit = {
        get choose() { return observe('choose', choose); },
        get scale() { return observe('get scale', 2); },
    };
    const convert = nonCallable ? null : function (input) {
        assert.equal(this, undefined);
        assert.equal(input, value ?? '');
        return observe('convert', { [Symbol.toPrimitive]() { return observe('coerce', 12); } });
    };
    set(convert);
    const result = run(base, value, lookup, unit, convert);
    return [effects, result instanceof TypeError ? 'TypeError' : result];
}

try {
    const original = await load(source);
    const generated = await load(emitted);
    const selected = kind !== 'parameter' && kind !== 'module';
    const failures = [undefined, 'get method', 'get read', 'call read', 'convert', 'get scale', 'coerce', 'call method'];
    if (selected) failures.push('choose');
    if (kind.startsWith('late_')) failures.push('get late converter', 'call late converter');
    if (kind === 'saved_getter') failures.push('get converter');
    for (const value of [null, undefined, 0, false, '', 7]) {
        for (const fail of failures) {
            for (const nonCallable of [false, true]) {
                for (const choose of selected ? [false, true] : [true]) {
                    assert.deepEqual(trace(generated, value, fail, nonCallable, choose),
                        trace(original, value, fail, nonCallable, choose));
                }
            }
        }
    }
} finally {
    for (const dir of directories) rmSync(dir, {recursive: true, force: true});
}
