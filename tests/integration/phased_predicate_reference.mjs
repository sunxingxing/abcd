// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {dirname, join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, compiler, mode] = process.argv.slice(2);
function source(variant) {
    const method = variant === 'catchReceiver';
    const start = method ? 'export class Runner { async run(hooks, arg) {'
        : 'export async function run(hooks, arg) {';
    const construct = method ? 'const feed = state = new hooks.Feed();'
        : 'const feed = new hooks.Feed(); state = 1;';
    const advance = method ? '' : 'state++;';
    const caught = variant === 'ignoreCatchState' ? 'error' : 'state, error';
    return `${start}
        let state = hooks.empty;
        try {
            const limit = await hooks.wait(Boolean(arg));
            ${construct}
            feed.get().set('first', String(arg?.first));
            ${advance}
            feed.get().set('second', String(arg?.second));
            ${advance}
            feed.get().set('third', limit > String(arg?.third) ? limit : 0);
            return feed;
        } catch (error) {
            return hooks.log(${caught});
        }
    }${method ? '}' : ''}`;
}

async function observe(module, argument, bound, failure, rejectAwait) {
    const events = [];
    const fault = Symbol('operation failed');
    const empty = Symbol('before construction');
    let receiver, writes = 0, converter = 0;
    const track = (...event) => {
        events.push(event);
        if (events.length === failure) throw fault;
    };
    const limit = {valueOf() { track('compare'); return bound; }};
    const hooks = {
        get empty() { track('read initial state'); return empty; },
        async wait(value) {
            assert.equal(this, hooks);
            track('wait', value);
            if (rejectAwait) throw fault;
            return limit;
        },
        get Feed() {
            track('read constructor');
            return class Feed {
                constructor() { receiver = this; track('construct'); }
                get() { assert.equal(this, receiver); track('get receiver'); return this; }
                get set() {
                    const version = writes;
                    track('read setter', version);
                    return function (key, value) {
                        assert.equal(this, receiver);
                        track('call setter', version, key, value === limit ? 'limit' : value);
                    };
                }
            };
        },
        log(...values) {
            assert.equal(this, hooks);
            assert.equal(values.pop(), fault);
            track('catch', ...values.map(value => value === receiver ? 'receiver' : value === empty ? 'initial' : value));
            return 'handled';
        },
    };
    const input = argument === 'present' ? {} : argument === 'null' ? null : undefined;
    if (input) {
        for (const [index, key] of ['first', 'second', 'third'].entries()) {
            Object.defineProperty(input, key, {get() {
                track('read optional argument', key);
                writes++;
                converter++;
                return {[Symbol.toPrimitive](hint) { track('convert input', key, hint); return index + 4; }};
            }});
        }
    }
    const original = Object.getOwnPropertyDescriptor(globalThis, 'String');
    Object.defineProperty(globalThis, 'String', {configurable: true, get() {
        const version = converter;
        track('read converter', version);
        return function (value) {
            assert.equal(this, undefined);
            track('call converter', version);
            return original.value(value);
        };
    }});
    try {
        const result = module.Runner ? await new module.Runner().run(hooks, input) : await module.run(hooks, input);
        return {events, result: result === receiver ? 'receiver' : result};
    } catch (error) {
        assert.equal(error, fault);
        return {events, result: 'threw'};
    } finally {
        Object.defineProperty(globalThis, 'String', original);
    }
}

function observeShortCircuit(module, responseKind, result, failure) {
    const events = [];
    const fault = Symbol('failed observation');
    let revision = 0;
    const track = (...event) => {
        events.push(event);
        if (events.length === failure) throw fault;
    };
    const response = responseKind === 'null' ? null : responseKind === 'undefined' ? undefined : {
        get code() { track('read code'); return responseKind === 'success' ? 200 : 400; },
        get message() { track('read message'); ++revision; return result; },
        get payload() { track('read payload'); ++revision; return 12; },
    };
    const receiver = {};
    for (const name of ['ok', 'fail']) {
        Object.defineProperty(receiver, name, {get() {
            const version = revision;
            track('read method', name, version);
            return function (value) {
                assert.equal(this, receiver);
                track('invoke', name, version, value === fault ? 'fault' : value);
                return name;
            };
        }});
    }
    try {
        return {value: module.run(receiver, response), events};
    } catch (error) {
        assert.equal(error, fault);
        return {value: 'uncaught', events};
    }
}

const scratch = mkdtempSync(join(tmpdir(), 'abcd-phased-predicate-reference-'));
const compiled = mkdtempSync(join(dirname(engine), 'phased-predicate-reference-'));
function observeNestedOptional(run, initial, later, mode, fault) {
    const events = [];
    const marker = {};
    const track = event => {
        events.push(event);
        if (event === fault) throw marker;
    };
    const receiver = {get inner() {
        track('inner lookup');
        if (mode === 'noncallable') return 3;
        return function(index, value) {
            assert.equal(this, receiver);
            assert.equal(index, 0);
            track('inner call');
            return [index, value];
        };
    }};
    const api = {get outer() {
        track('outer lookup');
        return function(value) {
            assert.equal(this, api);
            track('outer call');
            return value;
        };
    }};
    let count = 0;
    const input = initial === 'absent' ? null : {get a() {
        if (++count === 1) {
            track('first getter');
            Object.defineProperty(api, 'outer', {value() { track('replacement call'); }});
            return initial === 'empty' ? undefined : receiver;
        }
        track('second getter');
        return later === 'empty' ? null : {get b() { track('argument getter'); return false; }};
    }};
    const result = run(api, input, error => {
        events.push('catch');
        return error === marker ? 'marker' : error.name;
    });
    return {result, events};
}
async function recover(variant, api, level, input) {
    const name = variant + '-O' + level;
    const destination = join(scratch, name);
    const abc = join(compiled, name + '.abc');
    execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', `--target-api-version=${api}`,
        `--opt-level=${level}`, `--output=${abc}`, input]);
    execFileSync(engine, [abc, destination, '--debug-artifacts', '--workers', '8']);
    const {records} = JSON.parse(readFileSync(join(destination, 'manifest.json'), 'utf8'));
    const record = records.find(row => row.source_status !== 2);
    assert.ok(record?.source_complete, `${variant}/O${level}: ${JSON.stringify(record?.source_failure)}`);
    return import(pathToFileURL(join(destination, record.source)));
}
async function checkLazyComparison() {
    async function observe(run, present, current, failure) {
        const events = [];
        const fault = Symbol('access');
        function track(...args) {
            events.push(args);
            if (events.length === failure) throw fault;
        }
        const sink = {
            get report() {
                track('lookup');
                return function (...args) {
                    assert.equal(this, sink);
                    track('invoke', ...args);
                    return args[1];
                };
            },
        };
        const target = {
            get sink() { track('receiver'); return sink; },
            get current() {
                track('current');
                return current == null ? current : {get key() { track('right'); return current; }};
            },
        };
        const item = present ? {get key() { track('left'); return 1; }} : null;
        try {
            return {result: await run(target, item, 'tag'), events};
        } catch (error) {
            assert.equal(error, fault);
            return {threw: true, events};
        }
    }
    let scenarios = 0;
    for (const [variant, condition, levels = [0, 1, 2]] of [
        ['lazyAnd', '!!item && item.key !== target.current?.key'],
        ['lazyOr', '!item || item.key === target.current?.key'],
        ['lazyTernary', 'item ? item.key !== target.current?.key : false'],
        ['lazyNullish', '!!item && item.key !== (target.current?.key ?? 1)'],
        // O2 carries this predicate through the same eager operand interval.
        // O0 still lacks the enclosing call Reference before this stage.
        ['lazyFallback', '!!item && item.key !== (target.current?.key || 1)', [1, 2]],
    ]) {
        const code = `export async function run(target, item, tag) {
            return target.sink.report(tag, ${condition}, item ? 1 : 0);
        }`;
        const original = await import('data:text/javascript,' + encodeURIComponent(code));
        const input = join(compiled, variant + '.js');
        writeFileSync(input, code);
        for (const level of levels) {
            const restored = await recover(variant, 18, level, input);
            for (const present of [false, true]) for (const current of [null, undefined, 0, 1, 2]) {
                const {events} = await observe(original.run, present, current, 0);
                for (let failure = 0; failure <= events.length; ++failure) {
                    assert.deepEqual(await observe(restored.run, present, current, failure),
                        await observe(original.run, present, current, failure));
                    ++scenarios;
                }
            }
        }
    }
    return scenarios;
}

async function checkNestedOptional() {
    const code = `export function run(api, input, fail) {
        try { return api.outer(input?.a?.inner(0, input?.a?.b)); }
        catch (error) { return fail(error); }
    }`;
    const variant = 'nestedOptionalArgument';
    const original = await import('data:text/javascript,' + encodeURIComponent(code));
    const input = join(compiled, variant + '.js');
    writeFileSync(input, code);
    let scenarios = 0;
    for (const level of [0, 1, 2]) {
        const restored = await recover(variant, 18, level, input);
        for (const initial of ['absent', 'empty', 'present'])
            for (const later of ['empty', 'present'])
                for (const mode of ['valid', 'noncallable']) {
                    const {events} = observeNestedOptional(original.run, initial, later, mode);
                    assert.equal(events[0], 'outer lookup');
                    assert.ok(!events.includes('replacement call'));
                    for (const fault of [undefined, ...events.filter(event => event !== 'catch')]) {
                        assert.deepEqual(observeNestedOptional(restored.run, initial, later, mode, fault),
                            observeNestedOptional(original.run, initial, later, mode, fault));
                        ++scenarios;
                    }
                }
    }
    return scenarios;
}

async function observeNestedPredicate(module, options, failure) {
    const events = [];
    const marker = {};
    const track = event => {
        events.push(event);
        if (events.length === failure) throw marker;
    };
    const stable = {};
    const replacement = () => { throw new Error('Reevaluated member Reference'); };
    const output = {get write() {
        track('outer lookup');
        return function(...args) {
            assert.equal(this, output);
            assert.equal(args[1], stable);
            track('outer call');
            return [args[0], args[2]];
        };
    }};
    const chooser = {get select() {
        track('inner lookup');
        return function(value) {
            assert.equal(this, chooser);
            track('inner call');
            return value;
        };
    }};
    const source = {get(state) {
        assert.equal(this, source);
        assert.equal(state, input);
        track('read optional base');
        Object.defineProperty(output, 'write', {value: replacement});
        Object.defineProperty(chooser, 'select', {value: replacement});
        if (options.absent) return null;
        return {get tone() { track('read optional field'); return options.tone; }};
    }};
    const input = {
        get force() { track('short-circuit input'); return options.force; },
        get chooser() { track('read inner receiver'); return chooser; },
        get source() { track('read optional receiver'); return source; },
        toString() { track('convert earlier argument'); return 'input'; },
    };
    const colours = {};
    for (const key of ['high', 'low']) {
        Object.defineProperty(colours, key, {get() {
            track('select ' + key);
            return {get tone() { track('read ' + key); return key; }};
        }});
    }
    const result = await module.make(input)(output, () => {
        track('load');
        return stable;
    }, colours, error => {
        assert.equal(error, marker);
        events.push('catch');
        return 'handled';
    });
    return {events, result};
}

async function checkNestedPredicateReference() {
    let scenarios = 0;
    for (const async of [false, true]) {
        const variant = async ? 'awaitedNestedPredicate' : 'nestedPredicate';
        const code = `export function make(state) {
            return ${async ? 'async ' : ''}function run(output, load, colours, errors) {
                try {
                    const value = ${async ? 'await ' : ''}load();
                    return output.write(String(state), value,
                        state.force || state.chooser.select(state.source.get(state)?.tone) !== "warm"
                            ? colours.high.tone : colours.low.tone);
                } catch (error) { return errors(error); }
            };
        }`;
        const original = await import('data:text/javascript,' + encodeURIComponent(code));
        const input = join(compiled, variant + '.js');
        writeFileSync(input, code);
        const restored = await recover(variant, 18, 2, input);
        for (const force of [false, true]) for (const absent of [false, true]) for (const tone of ['warm', 'cold']) {
            const options = {force, absent, tone};
            const normal = await observeNestedPredicate(original, options, 0);
            assert.ok(normal.events.indexOf('outer lookup') < normal.events.indexOf('convert earlier argument'));
            assert.equal(normal.events.includes('inner lookup'), !force);
            assert.equal(normal.events.includes('read optional field'), !force && !absent);
            for (let failure = 0; failure <= normal.events.length; ++failure) {
                assert.deepEqual(await observeNestedPredicate(restored, options, failure),
                    await observeNestedPredicate(original, options, failure));
                ++scenarios;
            }
        }
    }
    return scenarios;
}

function observeConditionalArgument(run, flag, argument, key, failure) {
    const events = [];
    const marker = new Error('conditional argument failed');
    const track = (...event) => {
        events.push(event);
        if (events.length === failure) throw marker;
    };
    let revision = 0;
    const receiver = {get send() {
        track('outer callee');
        return function (...args) {
            assert.equal(this, receiver);
            track('outer call');
            return args;
        };
    }};
    const cell = {
        options: {title: 'title'},
        foo: {value: ['value']},
        get flag() { track('flag'); return flag; },
        get fallback() { track('fallback'); return 'fallback'; },
    };
    const input = argument === 'null' ? null : argument === 'undefined' ? undefined : {
        ready: true, quantity: 0, value: 'value', other: 'tail',
        get key() {
            ++revision;
            track('optional argument');
            Object.defineProperty(receiver, 'send', {
                value() { throw new Error('outer callee was read again'); },
            });
            return key;
        },
    };
    const number = Object.getOwnPropertyDescriptor(globalThis, 'Number');
    const now = Date.now;
    Object.defineProperty(globalThis, 'Number', {configurable: true, get() {
        const version = revision;
        track('inner callee', version);
        return function (value) {
            assert.equal(this, undefined);
            track('inner call', version);
            return number.value(value);
        };
    }});
    Date.now = () => { track('earlier argument'); return 12; };
    const caught = [];
    try {
        const result = run(receiver, cell, input, caught);
        return {result, caught, events};
    } finally {
        Date.now = now;
        Object.defineProperty(globalThis, 'Number', number);
    }
}

async function checkConditionalArgumentPrefix() {
    const code = `export function run(receiver, cell, input, log) {
        function work() {
            try {
                return receiver.send(Date.now(), cell.options?.title || "", input?.ready,
                    cell.foo?.value || [], input?.quantity ?? 0,
                    !cell.flag ? Number(input?.key) ? cell.fallback : input?.value || cell.fallback : cell.fallback,
                    input?.other || "");
            } catch (error) { log.push(error.name); }
        }
        return work();
    }`;
    const variant = 'conditionalArgumentPrefix';
    const original = await import('data:text/javascript,' + encodeURIComponent(code));
    const input = join(compiled, variant + '.js');
    writeFileSync(input, code);
    const restored = await recover(variant, 24, 2, input);
    let scenarios = 0;
    for (const flag of [false, true]) for (const argument of ['null', 'undefined', 'present']) {
        for (const key of [0, 1]) {
            const normal = observeConditionalArgument(original.run, flag, argument, key, 0);
            assert.equal(normal.events.some(([event]) => event === 'inner call'), !flag);
            for (let failure = 0; failure <= normal.events.length; ++failure) {
                assert.deepEqual(observeConditionalArgument(restored.run, flag, argument, key, failure),
                    observeConditionalArgument(original.run, flag, argument, key, failure));
                ++scenarios;
            }
        }
    }
    return scenarios;
}

async function checkCompletedBeforeLookup() {
    const shapes = [
        ['awaitedArgument', 'await api.db().query(value?.uuid)', 'api.parse(result?.content)', false],
        ['computedAwaitedArgument', 'await api.db()[api.key](value?.uuid)', 'api.parse(result?.content)', false],
        ['plainAfterAwait', 'await api.db().query(value?.uuid)', 'parser(result?.content)', false],
        ['lookupBeforeAwait', 'await api.parse((await api.db().query(value?.uuid))?.content)', 'result', true],
    ];
    const observe = async (module, present, emptyResult, failure, rejects) => {
        const events = [];
        const marker = Symbol('phase failure');
        const at = (name, result) => {
            events.push(name);
            if (events.length === failure) throw marker;
            return result;
        };
        const replaced = () => assert.fail('The Reference was evaluated twice');
        const row = emptyResult ? null : {get content() {
            Object.defineProperty(api, 'parse', {value: replaced});
            return at('content', 'row');
        }};
        const receiver = {get query() {
            return at('query lookup', async function (key) {
                assert.equal(this, receiver);
                at('query call');
                assert.equal(key, present ? 'id' : undefined);
                await 0;
                if (rejects) throw marker;
                return at('query completed', row);
            });
        }};
        const parse = value => at('parse call', value);
        const api = {
            db() { assert.equal(this, api); return at('open database', receiver); },
            get key() { return at('key', 'query'); },
            get parse() {
                return at('parse lookup', function (value) { assert.equal(this, api); return parse(value); });
            },
            write(_input, value, tone) { assert.equal(this, api); return at('write', [value, tone]); },
            force: false,
            chooser: {select(value) { return at('select', value); }},
            source: {get() { return at('source', {tone: 'warm'}); }},
            high: {tone: 'high'}, low: {tone: 'low'},
            handle(error) { assert.equal(error, marker); events.push('catch'); return 'caught'; },
        };
        const value = present ? {get uuid() {
            Object.defineProperty(receiver, 'query', {value: replaced});
            return at('uuid', 'id');
        }} : null;
        const result = await module.make(undefined, parse)(api, value);
        return {events, result};
    };
    let comparisons = 0;
    for (const [variant, first, second, nested] of shapes) {
        const code = `export function make(db, parser) {
            return async function run(api, value) {
                try {
                    const result = ${first};
                    const reported = ${second};
                    return api.write(String(value), reported,
                        api.force || api.chooser.select(api.source.get(value)?.tone) !== "warm"
                            ? api.high.tone : api.low.tone);
                } catch (error) { return api.handle(error); }
            };
        }`;
        const original = await import('data:text/javascript,' + encodeURIComponent(code));
        const input = join(compiled, variant + '.js');
        writeFileSync(input, code);
        const restored = await recover(variant, 18, 2, input);
        for (const present of [false, true]) for (const emptyResult of [false, true]) {
            const {events} = await observe(original, present, emptyResult, 0, false);
            if (events.includes('parse lookup'))
                assert.equal(events.indexOf('parse lookup') < events.indexOf('query completed'), nested);
            for (let failure = 0; failure <= events.length; ++failure) {
                assert.deepEqual(await observe(restored, present, emptyResult, failure, false),
                    await observe(original, present, emptyResult, failure, false), variant);
                ++comparisons;
            }
            assert.deepEqual(await observe(restored, present, emptyResult, 0, true),
                await observe(original, present, emptyResult, 0, true), variant);
            ++comparisons;
        }
    }
    return comparisons;
}

async function checkGuardedPredicateComposition() {
    const observe = (module, accepts, failAt) => {
        const events = [];
        const failure = new Error('phase operation');
        let early = true;
        let count = 0;
        const mark = (name, result) => {
            events.push(name);
            if (!early && ++count === failAt) throw failure;
            return result;
        };
        const input = {};
        const original = function(value) {
            assert.equal(this, sink);
            return mark('consume', value === input ? 'input' : value);
        };
        const sink = {
            get consume() { return mark('lookup consume', original); },
            recover(error) {
                assert.equal(this, sink);
                if (early) {
                    assert.equal(error.name, 'ReferenceError');
                    events.push('catch TDZ');
                } else {
                    assert.equal(error, failure);
                    events.push('catch original');
                }
                return 'handled';
            },
        };
        const make = install => {
            const replacement = {
                format(x) {
                    assert.equal(this, replacement);
                    assert.equal(x, input);
                    return mark('new format', 'new');
                },
            };
            const helper = {
                get test() {
                    return mark('lookup test', function(x) {
                        assert.equal(this, helper);
                        assert.equal(x, input);
                        Object.defineProperty(sink, 'consume', {
                            value() { assert.fail('repeated consume lookup'); },
                        });
                        if (install) install(replacement);
                        return mark('test', accepts);
                    });
                },
                format(x) {
                    assert.equal(this, helper);
                    assert.equal(x, input);
                    return mark('old format', 'old');
                },
            };
            return helper;
        };
        const run = module.setup(make, earlyRun => assert.equal(earlyRun(sink, input), 'handled'));
        assert.deepEqual(events, ['lookup consume', 'catch TDZ']);
        early = false;
        const result = run(sink, input);
        return {events, count, result};
    };
    let comparisons = 0;
    for (const [name, binding] of [['guarded-constant', 'const helper = make();'],
        ['guarded-reassigned', 'let helper = make(value => { helper = value; });']]) {
        const code = `export function setup(make, before) {
            function run(sink, x) {
                try { return sink.consume(helper.test(x) ? x : helper.format(x)); }
                catch (error) { return sink.recover(error); }
            }
            before(run);
            ${binding}
            return run;
        }`;
        const original = await import('data:text/javascript,' + encodeURIComponent(code));
        const input = join(compiled, name + '.js');
        writeFileSync(input, code);
        for (const level of [0, 1, 2]) {
            const recovered = await recover(name, 18, level, input);
            for (const accepts of [false, true]) {
                const expected = observe(original, accepts, 0);
                assert.equal(expected.result, accepts ? 'input' : name === 'guarded-constant' ? 'old' : 'new');
                for (let failAt = 0; failAt <= expected.count; ++failAt) {
                    assert.deepEqual(observe(recovered, accepts, failAt),
                        observe(original, accepts, failAt), `${name}/O${level}/${accepts}/${failAt}`);
                    ++comparisons;
                }
            }
        }
    }
    console.log(`${comparisons} guarded predicate composition comparisons`);
}

async function checkPreviousCatchPrefix() {
    const code = `export function run(owner, ViewUtils) {
        const utils = owner.getUIContext().getComponentUtils();
        try {
            const rect = utils.getRectangleById("TitleContent");
            owner.titleContentHeight = ViewUtils.px2vp(rect?.size?.height ?? 0);
        } catch (error) {}
    }`;
    const load = text => import('data:text/javascript,' + encodeURIComponent(text));
    const original = await load(code);
    const variant = 'previousCatchPrefix';
    const input = join(compiled, variant + '.js');
    writeFileSync(input, code);

    function observe(module, shape, failure) {
        const events = [];
        const fault = {};
        let revision = 0;
        const note = (event, value) => {
            events.push([event, value]);
            if (event === failure) throw fault;
        };
        const geometry = {
            getRectangleById(id) {
                assert.equal(this, geometry);
                assert.equal(id, 'TitleContent');
                note('rectangle');
                if (shape === 'no rectangle') return null;
                return {get size() {
                    note('size', ++revision);
                    if (shape === 'no size') return undefined;
                    return {get height() { note('height'); return shape; }};
                }};
            },
        };
        const context = {getComponentUtils() {
            assert.equal(this, context);
            note('utils');
            return geometry;
        }};
        const owner = {
            getUIContext() {
                assert.equal(this, owner);
                note('context');
                return context;
            },
            set titleContentHeight(value) { note('store', value); },
        };
        const view = {get px2vp() {
            const snapshot = revision;
            note('lookup', snapshot);
            return function(value) {
                assert.equal(this, view);
                note('invoke', [snapshot, revision, value]);
                return value;
            };
        }};
        try {
            module.run(owner, view);
            return {events, threw: false};
        } catch (error) {
            assert.equal(error, fault);
            return {events, threw: true};
        }
    }

    let scenarios = 0;
    for (const api of [12, 24]) {
        const restored = await recover(`${variant}-api${api}`, api, 2, input);
        for (const shape of ['no rectangle', 'no size', null, undefined, false, -0, '', 20]) {
            const {events} = observe(original, shape);
            for (const fault of [undefined, ...events.map(([site]) => site)]) {
                assert.deepEqual(observe(restored, shape, fault), observe(original, shape, fault),
                    `${variant} API${api} ${shape} ${fault}`);
                ++scenarios;
            }
        }
    }
    const moved = await load(code.replace(
        'const utils = owner.getUIContext().getComponentUtils();\n        try {',
        'try { const utils = owner.getUIContext().getComponentUtils();'));
    assert.notDeepEqual(observe(moved, 20, 'utils'), observe(original, 20, 'utils'));
    const early = await load(code.replace(
        'owner.titleContentHeight = ViewUtils.px2vp(rect?.size?.height ?? 0);',
        'const height = rect?.size?.height ?? 0; owner.titleContentHeight = ViewUtils.px2vp(height);'));
    assert.notDeepEqual(observe(early, 20), observe(original, 20));
    console.log(`${scenarios} retained predicate prefix comparisons and two catch/order counterexamples`);
}

try {
    if (mode === 'completed-before-lookup') {
        console.log(`${await checkCompletedBeforeLookup()} completed-before-lookup Reference traces`);
    } else await checkPhasedPredicates();
} finally {
    rmSync(compiled, {recursive: true, force: true});
    rmSync(scratch, {recursive: true, force: true});
}

async function checkSelectionInSharedArm() {
    const variants = {
        joinedArm: '(value.test(argument) >= 0 || second === 1) ? argument + (inner ? "x" : "z") : "no"',
        orArm: '(value.test() >= 0 || flags.second) ? value + (flags.inner ? "x" : "z") : "no"',
        andArm: '(value.test() >= 0 && flags.second) ? "no" : value + (flags.inner ? "x" : "z")',
        scalarArm: '(value.test() >= 0 || flags.second) ? value + "x" : "no"',
    };
    const observe = (module, joined, test, second, inner, fault) => {
        const events = [];
        const marker = {};
        const step = (name, value) => {
            events.push(name);
            if (name === fault) throw marker;
            return value;
        };
        const target = {get send() {
            return step('lookup send', function (value) {
                assert.equal(this, target);
                return step('send', value);
            });
        }};
        const value = {
            get test() {
                return step('lookup test', function () {
                    assert.equal(this, value);
                    return step('test', test);
                });
            },
            [Symbol.toPrimitive]() { return step('coerce', 'arg'); },
        };
        const flags = {
            get second() { return step('second', second); },
            get inner() { return step('inner', inner); },
        };
        const result = joined ? module.run(target, value, 'arg', Number(second), inner)
            : module.run(target, value, flags);
        return {events, result: result === marker ? 'caught' : result};
    };
    let traces = 0;
    for (const [variant, expression] of Object.entries(variants)) {
        const joined = variant === 'joinedArm';
        const parameters = joined ? 'argument, second, inner' : 'flags';
        const code = `export function run(target, value, ${parameters}) {
            try { return target.send(${expression}); } catch (error) { return error; }
        }`;
        const original = await import('data:text/javascript,' + encodeURIComponent(code));
        const input = join(compiled, variant + '.js');
        writeFileSync(input, code);
        for (const level of [0, 1, 2]) {
            const recovered = await recover(variant, 18, level, input);
            for (const test of [-1, 1]) for (const second of [false, true]) for (const inner of [false, true]) {
                const expected = observe(original, joined, test, second, inner);
                assert.deepEqual(observe(recovered, joined, test, second, inner), expected);
                ++traces;
                for (const fault of expected.events) {
                    assert.deepEqual(observe(recovered, joined, test, second, inner, fault),
                        observe(original, joined, test, second, inner, fault), `${variant} O${level} ${fault}`);
                    ++traces;
                }
            }
        }
    }
    return traces;
}

async function checkRetainedConditionInput() {
    const body = second => `return target.send((target.test(argument) >= 0 || ${second})
        ? argument + (flag ? "x" : "z") : "no");`;
    const cases = {
        preparedCall: `try { const saved = prepare(); ${body('saved >= 0')} } catch (error) { return error; }`,
        preparedArray: `try { const saved = [prepare()]; ${body('saved[0] >= 0')} } catch (error) { return error; }`,
        preparedOutside: `const saved = prepare(); try { ${body('saved >= 0')} } catch (error) { return error; }`,
        lazyPreparation: `try { ${body('prepare() >= 0')} } catch (error) { return error; }`,
    };
    const observe = (module, test, limit, flag, fault) => {
        const events = [];
        const marker = {};
        const step = (name, result) => {
            events.push(name);
            if (name === fault) throw marker;
            return result;
        };
        const target = {
            get send() { return step('read send', function (value) {
                assert.equal(this, target);
                return step('send', value);
            }); },
            get test() { return step('read test', function (value) {
                assert.equal(this, target);
                assert.equal(value, 'arg');
                return step('test', test);
            }); },
        };
        const prepare = () => step('prepare', {
            [Symbol.toPrimitive]() { return step('coerce saved', limit); },
        });
        try {
            const result = module.run(target, prepare, 'arg', flag);
            return {events, result: result === marker ? 'caught' : result};
        } catch (error) {
            assert.equal(error, marker);
            return {events, result: 'propagated'};
        }
    };
    let traces = 0;
    for (const [name, source] of Object.entries(cases)) {
        const text = `export function run(target, prepare, argument, flag) { ${source} }`;
        const original = await import('data:text/javascript,' + encodeURIComponent(text));
        const input = join(compiled, name + '.js');
        writeFileSync(input, text);
        for (const level of [0, 1, 2]) {
            const output = await recover(name, 18, level, input);
            for (const test of [-1, 1]) for (const limit of [-1, 1]) for (const flag of [false, true]) {
                const normal = observe(original, test, limit, flag);
                for (const fault of [undefined, ...normal.events]) {
                    assert.deepEqual(observe(output, test, limit, flag, fault),
                        observe(original, test, limit, flag, fault), `${name} O${level} ${fault}`);
                    ++traces;
                }
            }
        }
    }
    return traces;
}

async function checkReferencesAfterFieldRecovery() {
    const retained = 'state.choose ? state.left : state.read()';
    const earlierCall = value =>
        `state.api.take(state.key, state.first + (${value} ?? state.backup()).value);`;
    const laterCall = `return state.sink.take({
        tone: state.a ? (state.b ? "x" : "z") : "plain", title: state.title
    }, state.select ? state.yes : state.no);`;
    const cases = {
        savedReference: `try { const input = ${retained}; ${earlierCall('input')}
            ${laterCall} } catch (error) { return error; }`,
        savedReferenceInCatch: `try { const input = ${retained}; ${earlierCall('input')}
            state.work(); } catch (error) { ${laterCall} }`,
        selectedInsideReference: `try { ${earlierCall(`(${retained})`)}
            ${laterCall} } catch (error) { return error; }`,
    };

    const observe = (module, choose, missing, flag, fault) => {
        const events = [];
        const marker = {};
        const step = (name, value) => {
            events.push(name);
            if (events.length === fault) throw marker;
            return value;
        };
        const receiver = name => ({get take() {
            const owner = this;
            return step(`lookup ${name}`, function (...values) {
                assert.equal(this, owner);
                return step(name, values);
            });
        }});
        const api = receiver('first call'), sink = receiver('second call');
        const entry = name => ({get value() { return step(name, 4); }});
        const state = {
            get choose() { return step('choose', choose); },
            get left() { return step('left', missing ? null : entry('left value')); },
            read() { return step('read', missing ? undefined : entry('read value')); },
            backup() { return step('backup', entry('backup value')); },
            get api() { return step('get first receiver', api); },
            get sink() { return step('get second receiver', sink); },
            get key() { return step('key', 'entry'); },
            get first() { return step('first operand', 3); },
            get a() { return step('a', flag); },
            get b() { return step('b', !choose); },
            get title() { return step('title', 'title'); },
            get select() { return step('select', missing); },
            get yes() { return step('yes', 1); },
            get no() { return step('no', 2); },
            work() { step('work'); throw marker; },
        };
        try {
            const result = module.run(state);
            return {events, result: result === marker ? 'caught' : result};
        } catch (error) {
            assert.equal(error, marker);
            return {events, result: 'propagated'};
        }
    };
    let traces = 0;
    for (const [name, body] of Object.entries(cases)) {
        const text = `export function run(state) { ${body} }`;
        const original = await import('data:text/javascript,' + encodeURIComponent(text));
        const input = join(compiled, name + '.js');
        writeFileSync(input, text);
        for (const level of [0, 1, 2]) {
            const output = await recover(name, 18, level, input);
            for (const choose of [false, true]) for (const missing of [false, true]) for (const flag of [false, true]) {
                const expected = observe(original, choose, missing, flag);
                for (let fault = 0; fault <= expected.events.length; ++fault) {
                    assert.deepEqual(observe(output, choose, missing, flag, fault),
                        observe(original, choose, missing, flag, fault), `${name} O${level} event ${fault}`);
                    ++traces;
                }
            }
        }
    }
    return traces;
}

async function checkPhasedPredicates() {
    let scenarios = await checkSelectionInSharedArm();
    scenarios += await checkRetainedConditionInput();
    scenarios += await checkReferencesAfterFieldRecovery();
    scenarios += await checkConditionalArgumentPrefix();
    scenarios += await checkNestedOptional();
    scenarios += await checkNestedPredicateReference();
    scenarios += await checkLazyComparison();
    await checkGuardedPredicateComposition();
    await checkPreviousCatchPrefix();
    for (const variant of ['catchLocal', 'catchReceiver', 'ignoreCatchState']) {
        const code = source(variant);
        const original = await import('data:text/javascript,' + encodeURIComponent(code));
        const input = join(compiled, variant + '.js');
        writeFileSync(input, code);
        for (const level of [0, 1, 2]) {
            const recovered = await recover(variant, 14, level, input);
            for (const argument of ['present', 'null', 'undefined']) for (const bound of [2, 8]) {
                const normal = await observe(original, argument, bound, 0, false);
                assert.equal(normal.result, 'receiver');
                for (let failure = 0; failure <= normal.events.length; ++failure) {
                    const expected = await observe(original, argument, bound, failure, false);
                    assert.deepEqual(await observe(recovered, argument, bound, failure, false), expected);
                    ++scenarios;
                }
                const rejected = await observe(original, argument, bound, 0, true);
                assert.equal(rejected.result, 'handled');
                assert.deepEqual(await observe(recovered, argument, bound, 0, true), rejected);
                ++scenarios;
            }
        }
    }
    for (const [variant, body] of [
        ['shortCircuitOr', 'target.fail(response?.message || "fallback");'],
        ['shortCircuitAnd', 'target.fail(response?.message && "fallback");'],
        ['shortCircuitTernary', 'target.fail((response == null ? undefined : response.message) || "fallback");'],
        ['shortCircuitBranch', 'if (response && response.code === 200) target.ok(response.payload); ' +
            'else target.fail(response?.message || "fallback");'],
        ['optionalOnly', 'target.fail(response?.message);'],
    ]) {
        const code = `export function run(target, response) {
            try { ${body} } catch (error) { target.fail(error); }
        }`;
        const original = await import('data:text/javascript,' + encodeURIComponent(code));
        const input = join(compiled, variant + '.js');
        writeFileSync(input, code);
        for (const level of [0, 1, 2]) {
            const recovered = await recover(variant, 18, level, input);
            for (const response of ['null', 'undefined', 'success', 'failure']) {
                for (const result of [undefined, null, '', 0, false, 'present']) {
                    const normal = observeShortCircuit(original, response, result, 0);
                    for (let failure = 0; failure <= normal.events.length; ++failure) {
                        assert.deepEqual(observeShortCircuit(recovered, response, result, failure),
                            observeShortCircuit(original, response, result, failure));
                        ++scenarios;
                    }
                }
            }
        }
    }
    console.log(`${scenarios} phased predicate Reference traces`);
}
