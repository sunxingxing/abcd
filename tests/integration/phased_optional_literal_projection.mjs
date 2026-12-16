// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import { execFileSync } from 'node:child_process';
import { mkdtempSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { join } from 'node:path';

const [engine, compiler] = process.argv.slice(2);
const moduleUrl = text => 'data:text/javascript;base64,' + Buffer.from(text).toString('base64');
const load = text => import(moduleUrl(text));
const source = member => `export async function request(service, context, now, parse, report) {
  const start = now();
  await service.request();
  const delay = now() - start;
  const result = service.getResponse();
  const data = {
    context,
    delay,
    message: "id: " + service?.getId() + ";active:" + service?.isActive() + "",
  };
  data.code = parse(service.getCode());
  ${member ? 'report.log(result?.description ?? "", data)' : 'report(result, data)'};
  return result;
}`;
const successiveLiteralSource = member => `export async function go(service, report, settings, sink) {
  try {
    const item = await service.read();
    ${member ? 'report.other({a: settings.code, b: item?.info, c: settings.detail})' :
      'sink({a: settings.code, b: settings.detail, c: item?.info})'};
    report.log(item, {
      a: settings.code, b: item?.info, c: settings.detail,
      message: "x" + item?.first + item?.second + item?.third,
    }, service);
    return item;
  } catch (error) { return error; }
}`;
const replayedArguments = `owner.callBack(data?.result, data?.action, {
        devId: profile.devId, filename: filename ?? "", fileSize: data?.fileSize ?? 0
      });`;
const sealedReferenceSource = form => {
  const body = `
    const data = profile?.services[0]?.data;
    const result = profile?.services[0].data?.result;
    let filename = data?.filename ?? "";
    const otherName = data?.fileName ?? "";
    if (checks.isEmpty(data?.filename)) filename = otherName;
    if (result === code.SUCCESS || (!filename.includes("Failed") && filename.length > 0)) {
      ${replayedArguments}
    }
    return true;`;
  return `export async function run(owner, profile, checks, code) {
    ${form === 'catch' ? `try { ${body} } catch (error) { return error; }` :
      (form === 'await' ? 'await owner.setUp();' : '') + body}
  }`;
};

async function observeSealedReference(run, form, shape, faultAt) {
  const trace = [];
  const fault = new Error('fault');
  const note = (...event) => { trace.push(event); if (trace.length === faultAt) throw fault; };
  let reads = 0, callbackVersion = 0;
  const data = {
    get filename() { note('filename'); return shape.failureName ? 'Failed' : null; },
    get fileName() { note('fileName'); return 'alternative'; },
    get result() { note('get result'); ++callbackVersion; return 'result'; },
    get action() { note('get action'); return 'action'; },
    get fileSize() { note('get fileSize'); return shape.size; },
  };
  const profile = {
    get services() {
      note('get services', ++reads);
      return reads === 1 ? [{get data() { note('get first data'); return shape.noData ? null : data; }}] :
        [{get data() { note('get second data'); return {result: shape.success ? 1 : 0}; }}];
    },
    get devId() { note('get devId'); return 'device'; },
  };
  const checks = {get isEmpty() {
    note('get isEmpty');
    return function (value) { note('isEmpty', this === checks, value); return shape.rename; };
  }};
  const code = {get SUCCESS() { note('get SUCCESS'); return 1; }};
  const owner = {
    setUp() { note('setUp', this === owner); },
    get callBack() {
      const version = callbackVersion;
      note('get callBack', version);
      return function (result, action, body) {
        note('callBack', this === owner, version, result, action, Reflect.ownKeys(body),
          body.devId, body.filename, body.fileSize);
      };
    },
  };
  try {
    const value = await run(owner, profile, checks, code);
    return {trace, value: value === fault ? 'caught' : value};
  } catch (error) {
    assert.equal(error, fault, form);
    return {trace, error: 'fault'};
  }
}

async function observeSuccessiveLiterals(go, failure, absent, member) {
  const trace = [];
  const token = {};
  const event = (name, value) => {
    trace.push(name);
    if (failure === name) throw token;
    return value;
  };
  const item = absent ? null : {
    get info() { return event('info', 7); },
    get first() { return event('first', { [Symbol.toPrimitive]() { return event('coerce', '1'); } }); },
    get second() { return event('second', '2'); },
    get third() { return event('third', '3'); },
  };
  const service = { read() {
    assert.equal(this, service);
    return event('read', failure === 'await' ? Promise.reject(token) : Promise.resolve(item));
  } };
  let codes = 0, details = 0;
  const settings = {
    get code() { return event(`code${++codes}`, 13); },
    get detail() { return event(`detail${++details}`, 17); },
  };
  let first, recorded;
  const sink = function (value) {
    assert.equal(this, member ? report : undefined);
    assert.deepEqual(Reflect.ownKeys(value), ['a', 'b', 'c']);
    first = value;
    event('sink');
  };
  const report = {
    get other() { return event('other lookup', sink); },
    get log() { return event('log lookup', function (response, value, original) {
      assert.equal(this, report);
      assert.equal(response, item);
      assert.equal(original, service);
      assert.notEqual(value, first);
      assert.deepEqual(Reflect.ownKeys(value), ['a', 'b', 'c', 'message']);
      assert.deepEqual(Object.getOwnPropertyDescriptor(value, 'c'),
        { value: 17, writable: true, enumerable: true, configurable: true });
      recorded = value;
      event('log');
    }); },
  };
  try {
    const result = await go(service, report, settings, sink);
    assert.ok(result === item || result === token);
    return { trace, first, recorded, completion: result === token ? 'caught' : 'normal' };
  } catch (error) {
    assert.equal(error, token);
    return { trace, first, recorded, completion: 'thrown' };
  }
}

async function observe(request, member, failure, responseKind) {
  const events = [];
  const token = {};
  const context = {};
  const event = name => {
    events.push(name);
    if (failure === name) throw token;
  };
  const response = responseKind === 'absent' ? null : {
    get description() {
      event('description');
      return responseKind === 'nullish' ? undefined : 'reason';
    },
  };
  const method = (name, result) => function() {
    assert.equal(this, service);
    event(name);
    return result;
  };
  const service = {
    request: method('request', Promise.resolve()),
    getResponse: method('response', response),
    get getId() {
      event('getId lookup');
      return method('getId', { [Symbol.toPrimitive]() { event('convert id'); return 17; } });
    },
    get isActive() {
      event('isActive lookup');
      return method('isActive', { [Symbol.toPrimitive]() { event('convert active'); return true; } });
    },
    getCode: method('getCode', 23),
  };
  if (failure === 'await') service.request = function() {
    assert.equal(this, service);
    event('request');
    return Promise.reject(token);
  };
  const now = () => {
    const name = events.length ? 'end time' : 'start time';
    event(name);
    return name === 'start time' ? 100 : 125;
  };
  const parse = code => {
    assert.equal(code, 23);
    event('parse');
    return 42;
  };
  const receive = function(first, data) {
    assert.equal(this, member ? reporter : undefined);
    event('report');
    assert.equal(first, member ? (responseKind === 'present' ? 'reason' : '') : response);
    assert.deepEqual(Reflect.ownKeys(data), ['context', 'delay', 'message', 'code']);
    assert.equal(data.context, context);
    assert.equal(Object.getPrototypeOf(data), Object.prototype);
    assert.deepEqual(Object.getOwnPropertyDescriptor(data, 'code'),
      { value: 42, writable: true, enumerable: true, configurable: true });
    assert.equal(data.delay, 25);
    assert.equal(data.message, 'id: 17;active:true');
  };
  const reporter = member ? { get log() { event('log lookup'); return receive; } } : receive;
  try {
    const result = await request(service, context, now, parse, reporter);
    assert.equal(result, response);
    return { events, thrown: false };
  } catch (error) {
    assert.equal(error, token);
    return { events, thrown: true };
  }
}

const constructorSource = (count, store) => {
  const items = [];
  for (let i = 0; i < count; ++i) {
    items.push(`new K({kind: style.value, index: ${i + 10}, target: input.transition?.[${i}],
      brush: {color: palette.live}, frames: config.frames, mode})`);
  }
  const constructed = `new L({key: "animations", priority: 1, style: palette.list}, [${items.join(', ')}])`;
  return `import {K, L, style, config, palette, mode} from "./support.js";
export class C { async f(input) {
  const root = await input.read();
  input.transition = root;
  ${store ? `input.items = ${constructed}; return input.items;` : `return ${constructed};`}
} }`;
};

let importInstance = 0;
async function observeConstructors(text, absent, fault) {
  const trace = [];
  const expectedError = {};
  const event = (kind, value) => {
    trace.push(kind);
    if (kind === fault) throw expectedError;
    return value;
  };
  function K(options) {
    assert.equal(new.target, K);
    assert.deepEqual(Reflect.ownKeys(options), ['kind', 'index', 'target', 'brush', 'frames', 'mode']);
    assert.deepEqual(Object.getOwnPropertyDescriptor(options, 'target'),
      {value: options.target, writable: true, enumerable: true, configurable: true});
    return event('K', {options});
  }
  function L(group, items) {
    assert.equal(new.target, L);
    return event('L', {group, items});
  }
  const root = absent ? null : {
    get 0() { return event('index 0', 'first'); },
    get 1() { return event('index 1', 'second'); },
  };
  let storedRoot, storedItems;
  const input = {
    read() { return event('read', fault === 'await' ? Promise.reject(expectedError) : Promise.resolve(root)); },
    get transition() { return event('get transition', storedRoot); },
    set transition(value) { storedRoot = event('set transition', value); },
    get items() { return event('get items', storedItems); },
    set items(value) { storedItems = event('set items', value); },
  };
  globalThis.abcdConstructorFixture = {
    K, L, mode: 'fixed',
    style: {get value() { return event('style', 'kind'); }},
    palette: {get live() { return event('color', 23); }, get list() { return event('list', 42); }},
    config: {get frames() { return event('frames', 51); }},
  };
  const support = moduleUrl(`export const {K,L,style,config,palette,mode} = globalThis.abcdConstructorFixture;
// ${++importInstance}`);
  try {
    assert.ok(text.includes('"./support.js"'));
    const {C} = await load(text.replaceAll('"./support.js"', JSON.stringify(support)));
    const value = await new C().f(input);
    return {trace, value, storedItems};
  } catch (error) {
    assert.equal(error, expectedError);
    return {trace, rejected: true, storedItems};
  } finally {
    delete globalThis.abcdConstructorFixture;
  }
}

async function observeOptionalRelease(run, releaseKind, failure) {
  const events = [], at = {}, finished = {}, wrong = {};
  const note = event => {
    events.push(event);
    if (failure === event) throw at;
  };
  const receiver = {
    get work() {
      note('work lookup');
      return function () {
        assert.equal(this, receiver);
        note('work call');
        return {then(resolve, reject) {
          events.push('await');
          if (failure === 'await') reject(at);
          else resolve(finished);
        }};
      };
    },
    get release() {
      note('release lookup');
      Object.defineProperty(receiver, 'release', {value() { throw wrong; }});
      if (releaseKind === 'null' || releaseKind === 'undefined' || releaseKind === 'noncallable')
        return releaseKind === 'null' ? null : releaseKind === 'undefined' ? undefined : 0;
      return function () {
        assert.equal(this, receiver);
        note('release call');
      };
    },
  };
  const make = () => { note('make'); return releaseKind === 'nil receiver' ? null : receiver; };
  const report = error => {
    assert.ok(error === at || error instanceof TypeError);
    events.push(error === at ? 'catch original' : 'catch TypeError');
    note('report');
    if (failure === 'report rejection') throw wrong;
  };
  try {
    const result = await run(make, report);
    return {events, result: result === finished ? 'finished' : result};
  } catch (error) {
    assert.ok(error === at || error === wrong);
    return {events, error: error === at ? 'original' : 'report failure'};
  }
}

function observeProtectedCalls(run, kinds, fault, arity) {
  const events = [];
  const marker = {get code() { note('error code'); return 'original'; }};
  function note(event) {
    events.push(event);
    if (event === fault) throw marker;
  }
  let lookups = 0;
  const receiver = {get next() {
    const index = lookups++;
    note(`lookup ${index}`);
    const kind = kinds[index];
    if (kind === 'missing') return null;
    if (kind === 'noncallable') return 1;
    return function (arg) {
      assert.equal(this, receiver);
      if (arity !== undefined) assert.equal(arguments.length, arity);
      note(`call ${index} ${arg}`);
      if (kind === 'null result') return null;
      if (kind === 'undefined result') return undefined;
      if (kind === 'falsy result') return false;
      return {get size() { note(`result ${index}`); return index + 10; }};
    };
  }};
  const args = {
    get key() { note('method key'); return 'next'; },
    get first() { note('first argument'); return 1; },
    get second() { note('second argument'); return 2; },
    prepare() { note('prepare state'); return 'prepared'; },
    get other() { note('fallback'); return 'fallback'; },
  };
  const normalize = value => typeof value === 'object' && value !== null ? 'result object' : value;
  let caught;
  const report = (code, prior) => {
    note('report');
    caught = [code, normalize(prior)];
  };
  try {
    const result = run(kinds[0] === 'nil receiver' ? null : receiver, args, report);
    return {events, caught, result: result.map(normalize)};
  } catch (error) {
    assert.ok(error === marker || error instanceof TypeError);
    return {events, caught, error: error === marker ? 'original' : 'TypeError'};
  }
}

function observeGuardedContinuation(run, config, fault) {
  const events = [];
  const failure = {};
  const note = event => {
    events.push(event);
    if (event === fault) throw failure;
  };
  const inner = { get size() { note('size'); return 37; } };
  const returned = {
    get size() { note('first size'); return inner; },
    get next() {
      note('next lookup');
      if (config.nextMissing) return null;
      return function(argument) {
        assert.equal(this, returned);
        assert.equal(argument, 9);
        note('next call');
        return inner;
      };
    },
  };
  const receiver = {
    get method() {
      note('method lookup');
      Object.defineProperty(this, 'method', {configurable: true, get() { assert.fail('method read twice'); }});
      if (config.method === 'missing') return undefined;
      if (config.method === 'null') return null;
      if (config.method === 'noncallable') return 0;
      return function(...args) {
        assert.equal(this, receiver);
        note('method call');
        assert.equal(args[0], config.argumentMissing ? undefined : config.alternate ? 5 : 11);
        if (args.length > 1) assert.equal(args[1], 7);
        if (config.result === 'null') return null;
        if (config.result === 'undefined') return undefined;
        if (config.result === 'false') return false;
        return returned;
      };
    },
    get argument() {
      note('argument lookup');
      Object.defineProperty(this, 'method', {configurable: true, get() { assert.fail('callee reread after argument'); }});
      return config.argumentMissing ? null : { get value() { note('argument value'); return 11; } };
    },
  };
  const hooks = {
    key() { note('method key'); return 'method'; },
    sizeKey() { note('size key'); return 'size'; },
    select() { note('select'); return config.alternate; },
    fallback() { note('fallback'); return 5; },
    extra() { note('extra'); return 7; },
    next() { note('next argument'); return 9; },
    after() { note('after first call'); },
    caught(error) {
      const kind = error === failure ? 'original' : error instanceof TypeError ? 'type' : null;
      assert.ok(kind);
      note(`caught ${kind}`);
      return kind;
    },
  };
  const result = run(receiver, hooks);
  return {events, result: result === inner ? 'inner' : result};
}

async function checkGuardedContinuations() {
  const variants = [
    ['named', 'return receiver.method?.(receiver.argument?.value)?.size;'],
    ['computed', 'return receiver[hooks.key()]?.(receiver.argument?.value)?.[hooks.sizeKey()];'],
    ['chained', 'return receiver.method?.(receiver.argument?.value, hooks.extra())?.next?.(hooks.next())?.size;'],
    ['selection', 'return receiver.method?.(hooks.select() ? hooks.fallback() : receiver.argument?.value)?.size;'],
    ['independent', 'const value = receiver.method?.(receiver.argument?.value); hooks.after(); return value?.size;'],
  ];
  let comparisons = 0;
  for (const [name, body] of variants) {
    const original = `export function run(receiver, hooks) {
      try { ${body} } catch (error) { return hooks.caught(error); }
    }`;
    const {run: expected} = await load(original);
    for (const api of [18, 24]) for (const level of [0, 1, 2]) {
      const label = `guarded-continuation-${name}-${api}-${level}`;
      const output = recoverText(label, original, level, [`--target-api-version=${api}`]);
      const path = join(directory, `${label}-recovered.mjs`);
      writeFileSync(path, output);
      execFileSync(compiler, ['--module', '--merge-abc', `--target-api-version=${api}`, `--opt-level=${level}`,
        `--output=${path}.abc`, path]);
      const {run: actual} = await load(output);
      for (const config of [{}, {method: 'missing'}, {method: 'null'}, {method: 'noncallable'},
        {argumentMissing: true}, {result: 'null'}, {result: 'undefined'}, {result: 'false'},
        {nextMissing: true}, ...(name === 'selection' ? [{alternate: true}] : [])]) {
        const trace = observeGuardedContinuation(expected, config, undefined);
        for (const fault of [undefined, ...trace.events.filter(event => !event.startsWith('caught '))]) {
          assert.deepEqual(observeGuardedContinuation(actual, config, fault),
            observeGuardedContinuation(expected, config, fault), `${label}/${JSON.stringify(config)}/${fault}`);
          ++comparisons;
        }
      }
    }
  }
  console.log(`${comparisons} protected optional continuation comparisons`);
}

const sharedFallbackSource = `export class View extends Object {
  constructor() {
    super();
    this.onRefresh = async arg => {
      this.reportExportTime.end({sourceType: this.params?.delegate?.sourceType ?? 0});
      this.reportExportTime.endBargain({sourceType: this.params?.delegate?.sourceType ?? 0});
      this.reportExportTime.endBargain2({sourceType: this.params?.delegate?.sourceType ?? 0});
    };
  }
}`;

async function observeSharedFallback(View, input, failure) {
  const view = new View();
  const events = [];
  const argumentsSeen = new Set();
  const marker = {};
  const note = (event, value) => {
    events.push([event, value]);
    if (event === failure) throw marker;
  };
  const reporter = {};
  let epoch = 0;
  let call = 0;
  for (const method of ['end', 'endBargain', 'endBargain2']) {
    Object.defineProperty(reporter, method, {get() {
      const captured = epoch;
      note(`lookup ${method}`, captured);
      return function (argument) {
        assert.equal(this, reporter);
        assert.deepEqual(Reflect.ownKeys(argument), ['sourceType']);
        assert.equal(argumentsSeen.has(argument), false);
        argumentsSeen.add(argument);
        note(`invoke ${method}`, [captured, epoch, argument.sourceType]);
        ++call;
      };
    }});
  }
  Object.defineProperties(view, {
    reportExportTime: {get() {
      note(`reporter ${call}`);
      return reporter;
    }},
    params: {get() {
      note(`params ${call}`, ++epoch);
      if (input === 'no params') return null;
      return {get delegate() {
        note(`delegate ${call}`);
        if (input === 'no delegate') return undefined;
        return {get sourceType() {
          note(`source type ${call}`);
          if (input === 'dynamic') return [null, false, -0][call];
          return input;
        }};
      }};
    }},
  });
  try {
    await view.onRefresh();
    return {events, threw: false};
  } catch (error) {
    assert.equal(error, marker);
    return {events, threw: true};
  }
}

const directory = mkdtempSync(join(process.cwd(), 'phased-optional-literal-projection-'));
function recoverText(name, original, level, compilerOptions = []) {
  const input = join(directory, name + '.js');
  const abc = join(directory, name + '.abc');
  const output = join(directory, name);
  writeFileSync(input, original);
  execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', `--record-name=${name}`,
    `--opt-level=${level}`, `--output=${abc}`, ...compilerOptions, input]);
  execFileSync(engine, [abc, output, '--debug-artifacts', '--workers', '8']);
  const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
  const record = manifest.records.find(item => item.source_status !== 2);
  assert.equal(record.source_status, 0, JSON.stringify(record.source_failure));
  return readFileSync(join(output, record.source), 'utf8');
}
const recover = (...args) => load(recoverText(...args));

async function checkNestedOptionalCallArguments() {
  const observe = async (run, mode, fault) => {
    const events = [], failure = {};
    const note = (name, result) => {
      events.push(name);
      if (name === fault) throw failure;
      return result;
    };
    const render = function (items, code) {
      events.push(['inner receiver', this === primary || this === secondary, Array.isArray(items), code]);
      return note('inner call', code);
    };
    const lookup = () => note('inner lookup', mode === 'noncallable' ? 3 : render);
    const secondary = {get render() { return lookup(); }};
    const primary = {
      get render() { return lookup(); },
      get secondary() { return note('secondary', mode === 'no secondary' ? undefined : secondary); },
    };
    const root = {get primary() { return note('primary', mode === 'no primary' ? null : primary); }};
    const state = {
      get report() {
        return note('outer lookup', function (value) {
          events.push(['outer receiver', this === state, value]);
          return note('outer call', value);
        });
      },
      get configuration() {
        for (const object of [primary, secondary]) {
          Object.defineProperty(object, 'render', {value: () => note('replacement inner')});
        }
        return note('configuration', mode === 'missing code' ? null : {get code() { return note('code', 11); }});
      },
      fail(error) { return note('handled', error === failure ? 'marker' : error.name); },
    };
    const getRoot = () => {
      Object.defineProperty(state, 'report', {value: () => note('replacement outer')});
      return note('load', mode === 'no root' ? null : root);
    };
    try { return {events, value: await run(state, getRoot)}; }
    catch (error) {
      if (error !== failure && !(error instanceof TypeError)) throw error;
      return {events, thrown: error === failure ? 'marker' : error.name};
    }
  };
  let comparisons = 0;
  for (const [name, callable, target, protection] of [
    ['shallow', 'function', 'load()?.primary', true],
    ['two-guards', 'function', 'load()?.primary?.secondary', true],
    ['await', 'async function', 'load()?.primary?.secondary', false],
    ['grouped', 'function', '(load()?.primary?.secondary)', false],
  ]) {
    const result = `${callable.startsWith('async') ? 'await ' : ''}state.report(
      ${target}.render({id: 7, items: []}.items, state.configuration?.code))`;
    const body = protection ? `try { return ${result}; } catch (error) { return state.fail(error); }` : `return ${result};`;
    const source = `export ${callable} run(state, load) { ${body} }`;
    const {run: baseline} = await load(source);
    const {run: recovered} = await recover(`call-argument-arm-${name}`, source, 2, ['--target-api-version=24']);
    for (const mode of ['present', 'no root', 'no primary', 'no secondary', 'missing code', 'noncallable']) {
      for (const fault of [undefined, 'outer lookup', 'load', 'primary', 'secondary', 'inner lookup',
        'configuration', 'code', 'inner call', 'outer call', 'handled']) {
        assert.deepEqual(await observe(recovered, mode, fault), await observe(baseline, mode, fault), `${name}/${mode}/${fault}`);
        ++comparisons;
      }
    }
  }
  return comparisons;
}

try {
  console.log(`${await checkNestedOptionalCallArguments()} nested optional call argument behavior comparisons`);
  await checkGuardedContinuations();
  let cases = 0;
  for (const [member, level] of [[false, 0], [false, 2], [true, 2]]) {
    const name = `literal-${member}-${level}`;
    const original = source(member);
    const baseline = (await load(original)).request;
    const {request: recovered} = await recover(name, original, level);
    const failures = [undefined, 'await', 'start time', 'request', 'end time', 'response',
      'getId lookup', 'getId', 'convert id', 'isActive lookup', 'isActive', 'convert active',
      'getCode', 'parse', 'report', ...(member ? ['log lookup', 'description'] : [])];
    for (const response of ['absent', 'nullish', 'present']) for (const failure of failures) {
      assert.deepEqual(await observe(recovered, member, failure, response),
        await observe(baseline, member, failure, response), JSON.stringify({ member, level, failure, response }));
      cases++;
    }
  }
  console.log(`${cases} staged object comparisons preserve field order, receiver, effects and rejection identity`);
  let checked = 0;
  for (const level of [0, 1, 2]) for (const member of [false, true]) {
    const name = `competing-literal-${level}-${member}`;
    const original = successiveLiteralSource(member);
    const {go: baseline} = await load(original);
    const {go: recovered} = await recover(name, original, level, ['--target-api-version=18']);
    for (const absent of [false, true]) for (const failure of [undefined, 'read', 'await', 'other lookup', 'sink',
      'log lookup', 'info', 'code1', 'code2', 'detail1', 'detail2', 'first', 'coerce', 'second', 'third', 'log']) {
      assert.deepEqual(await observeSuccessiveLiterals(recovered, failure, absent, member),
        await observeSuccessiveLiterals(baseline, failure, absent, member), JSON.stringify({ level, member, failure, absent }));
      ++checked;
    }
  }
  console.log(`${checked} object and argument selection comparisons`);
  let constructed = 0;
  for (const level of [0, 1, 2]) for (const [count, store] of [[1, true], [2, false]]) {
    const name = `constructor-fields-${level}-${count}`;
    const original = constructorSource(count, store);
    const recovered = recoverText(name, original, level, ['--target-api-version=18']);
    for (const absent of [false, true]) {
      const baseline = await observeConstructors(original, absent);
      for (const fault of [undefined, 'await', ...new Set(baseline.trace)]) {
        assert.deepEqual(await observeConstructors(recovered, absent, fault),
          await observeConstructors(original, absent, fault), JSON.stringify({level, count, absent, fault}));
        ++constructed;
      }
    }
  }
  console.log(`${constructed} nested constructor comparisons preserve field ordering and exceptional completion`);
  let replayed = 0;
  for (const form of ['async', 'catch', 'await']) for (const api of [12, 24]) {
    const original = sealedReferenceSource(form);
    const baseline = (await load(original)).run;
    const options = [`--target-api-version=${api}`];
    if (api === 12) options.push('--target-api-sub-version=beta3');
    const {run: recovered} = await recover(`sealed-reference-${form}-${api}`, original, 2, options);
    for (const success of [false, true]) for (const rename of [false, true])
      for (const observed of [
        {size: false}, {size: null, failureName: true}, {size: 4, noData: true},
      ]) {
        const shape = {...observed, success, rename};
        const plain = await observeSealedReference(baseline, form, shape, 0);
        for (let faultAt = 0; faultAt <= plain.trace.length; ++faultAt) {
          const expected = await observeSealedReference(baseline, form, shape, faultAt);
          assert.deepEqual(await observeSealedReference(recovered, form, shape, faultAt), expected,
            `${form}, API${api}, ${JSON.stringify(shape)}, event ${faultAt}`);
          ++replayed;
        }
      }
  }
  let releases = 0;
  for (const [name, initial, alternate] of [['shared', '', false], ['initialized', ' = undefined', false],
    ['returned', '', true]]) {
    const original = `export async function run(make, report) {
      let result${initial};
      try {
        const target = make();
        result = await target.work();
        target?.release?.();
        ${alternate ? 'return result;' : ''}
      } catch (error) { report(error); }
      return result;
    }`;
    const {run: baseline} = await load(original);
    for (const api of [12, 24]) {
      const {run: recovered} = await recover(`optional-release-${name}-${api}`, original, 2, [`--target-api-version=${api}`]);
      for (const kind of ['method', 'null', 'undefined', 'noncallable', 'nil receiver'])
        for (const failure of ['', 'make', 'work lookup', 'work call', 'await',
          'release lookup', 'release call', 'report', 'report rejection']) {
          assert.deepEqual(await observeOptionalRelease(recovered, kind, failure),
            await observeOptionalRelease(baseline, kind, failure), `${name} API${api} ${kind} ${failure}`);
          ++releases;
        }
    }
  }
  console.log(`${releases} optional release comparisons preserve receiver, catch snapshot and completion`);
  let protectedCalls = 0;
  const variants = [
    ['named', 'receiver?.next?.(args.first)', 'receiver?.next?.(args.second)'],
    ['computed', 'receiver?.[args.key]?.(args.first)', 'receiver?.[args.key]?.(args.second)'],
    ['result-access', 'receiver?.next?.(args.first).size', 'receiver?.next?.(args.second).size'],
    ['mandatory-method', 'receiver?.next(args.first)', 'receiver?.next(args.second)'],
  ];
  for (const [name, first, second] of variants) {
    const original = `export function run(receiver, args, report) {
      let a, b;
      try { a = ${first}; b = ${second}; }
      catch (error) { report(error?.code, a); }
      return [a, b];
    }`;
    const {run: baseline} = await load(original);
    for (const api of [12, 18, 24]) {
      const {run: recovered} = await recover(`protected-pair-${name}-${api}`, original, 2, [`--target-api-version=${api}`]);
      for (const kinds of [['nil receiver'], ['method', 'method'], ['missing', 'method'], ['method', 'missing'],
        ['noncallable', 'method'], ['method', 'noncallable']]) {
        const observed = observeProtectedCalls(baseline, kinds);
        for (const fault of [undefined, 'report', ...new Set(observed.events)]) {
          assert.deepEqual(observeProtectedCalls(recovered, kinds, fault),
            observeProtectedCalls(baseline, kinds, fault), `${name} API${api} ${kinds} ${fault}`);
          ++protectedCalls;
        }
      }
    }
  }
  console.log(`${protectedCalls} comparisons preserve separate method reads and the catch state of consecutive calls`);
  let emptyCalls = 0;
  for (const [name, body] of [
    ['named', 'a = args.prepare(); b = receiver.next?.()?.size;'],
    ['computed-result', 'a = args.prepare(); b = receiver.next?.()?.[args.key];'],
    ['consecutive', 'a = receiver.next?.(); b = receiver.next?.()?.size;'],
    ['computed-pair', 'a = receiver[args.key]?.(); b = receiver[args.key]?.()?.[args.key];'],
    ['separate', 'a = receiver.next?.(); b = a?.size;'],
    ['fallback', 'a = args.prepare(); b = receiver.next?.()?.size || args.other;'],
  ]) {
    const original = `export function run(receiver, args, report) {
      let a, b;
      try { ${body} } catch (error) { report(error?.code, a); }
      return [a, b];
    }`;
    const {run: baseline} = await load(original);
    for (const api of [12, 24]) for (const opt of [0, 1, 2]) {
      const {run: recovered} = await recover(`protected-empty-${name}-${api}-${opt}`, original, opt,
        [`--target-api-version=${api}`]);
      for (const kinds of [['nil receiver'], ['method', 'method'], ['missing', 'method'], ['method', 'missing'],
        ['noncallable', 'method'], ['method', 'noncallable'], ['null result', 'null result'],
        ['undefined result', 'undefined result'], ['falsy result', 'falsy result']]) {
        const observed = observeProtectedCalls(baseline, kinds, undefined, 0);
        for (const fault of [undefined, 'report', ...new Set(observed.events)]) {
          assert.deepEqual(observeProtectedCalls(recovered, kinds, fault, 0),
            observeProtectedCalls(baseline, kinds, fault, 0), `${name} API${api} O${opt} ${kinds} ${fault}`);
          ++emptyCalls;
        }
      }
    }
  }
  console.log(`${emptyCalls} zero-argument calls preserve arity, receiver, getter order and catch state`);
  let shared = 0;
  const {View: baselineView} = await load(sharedFallbackSource);
  for (const api of [12, 24]) {
    const {View: recovered} = await recover(`shared-fallback-api${api}-O2`, sharedFallbackSource, 2,
      [`--target-api-version=${api}`]);
    for (const input of ['no params', 'no delegate', null, undefined, false, -0, '', 'dynamic']) {
      const originalTrace = await observeSharedFallback(baselineView, input, undefined);
      for (const fault of [undefined, ...originalTrace.events.map(([event]) => event)]) {
        assert.deepEqual(await observeSharedFallback(recovered, input, fault),
          await observeSharedFallback(baselineView, input, fault), `shared fallback API${api} ${input} ${fault}`);
        ++shared;
      }
    }
  }
  console.log(`${shared} shared-fallback comparisons preserve each callee read and argument order`);
  const original = sealedReferenceSource('async');
  const earlyArgument = original.replace(replayedArguments,
    'const resultArgument = data?.result;\n' + replayedArguments.replace('data?.result', 'resultArgument'));
  const lostReceiver = original.replace(replayedArguments,
    replayedArguments.replace('owner.callBack(', '(0, owner.callBack)('));
  const traceMutant = async text => observeSealedReference((await load(text)).run, 'async',
    {success: true, rename: false, size: false}, 0);
  const expected = await traceMutant(original);
  for (const mutant of [earlyArgument, lostReceiver]) {
    assert.notEqual(mutant, original);
    assert.notDeepEqual(await traceMutant(mutant), expected);
  }
  console.log(`${replayed} sealed-reference comparisons and two detected receiver/order mutations`);
} finally {
  rmSync(directory, { recursive: true, force: true });
}
