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
const marker = {};
const savedFields = [
    'out', 'before', 'first', 'left', 'guard', 'produce', 'key', 'arg', 'observe',
    'pick', 'flag', 'yes', 'no', 'end', 'last', 'x', 'test', 'fail',
];
function traceSaved({run}, selected, flag, test, fail, replace) {
    const effects = [];
    let outReplaced = false;
    function observe(event, result, ...args) {
        effects.push([event, ...args]);
        if (event === fail) throw fault;
        return result;
    }
    const item = {get value() {
        return observe('get item.value', function () {
            return observe('call item.value', marker, this === item);
        });
    }};
    const input = selected === true ? item : selected;
    const catalog = {get value() { return observe('get catalog.value', input); }};
    const p = {};
    const callbacks = {
        out(value) { return value; },
        before() { return marker; },
        first() { return marker; },
        left(value) { return value; },
        guard(value, other) { return value === other; },
        produce() { return input; },
        key() { return 'value'; },
        pick() { return 'value'; },
        yes() { return marker; },
        no() { return null; },
        end(value) { return value; },
        last(value) { return value; },
        test() { return test; },
        fail(error) { return error; },
    };
    const fields = {flag, observe: undefined, arg: marker, x: marker};
    for (const name of savedFields) Object.defineProperty(p, name, {get() {
        const call = callbacks[name];
        if (!call) return observe('get ' + name, fields[name]);
        const event = name === 'out' && outReplaced ? 'replacement' : name;
        return observe('get ' + event, function (...args) {
            if (replace && (name === 'first' || name === 'key')) outReplaced = true;
            return observe('call ' + event, call(...args), this === p, ...args.map(x => x === item ? 'item' : x));
        });
    }});
    try { return {result: run(p, catalog), effects}; }
    catch (error) { return {error, effects}; }
}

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
    if (kind === 'saved_siblings') {
        const failures = [undefined, 'get item.value', 'call item.value', 'get catalog.value',
            ...savedFields.filter(name => name !== 'fail').flatMap(name => ['get ' + name, 'call ' + name])];
        for (const selected of [null, undefined, true]) {
            for (const flag of [false, true]) for (const test of [false, true]) {
                for (const fail of failures) for (const replace of [false, true]) {
                    const expected = traceSaved(original, selected, flag, test, fail, replace);
                    const actual = traceSaved(generated, selected, flag, test, fail, replace);
                    assert.deepEqual(actual.effects, expected.effects);
                    assert.equal(actual.result, expected.result);
                    assert.equal(actual.error, expected.error);
                }
            }
        }
    } else {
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
    }
} finally {
    for (const dir of directories) rmSync(dir, {recursive: true, force: true});
}
