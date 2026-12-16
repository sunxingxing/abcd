// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import { execFileSync } from 'node:child_process';
import { mkdtempSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { dirname, join } from 'node:path';
import { pathToFileURL } from 'node:url';

const [engine, compiler] = process.argv.slice(2);
const firstTrack = 'input.getTracker()?.(worker => worker.push(result))';
const inner = `{ onClick: () => input.ack(result), track: ${firstTrack} }`;
const argument = nested => `owner.send({
  result, action: ${nested}, track: input.getTracker()?.(worker => worker.push(input.ready)),
})`;
const variants = {
  nestedLookup: `export async function run(owner, input) {
    const result = input.ready;
    const packet = {action: owner.wrap({nested: owner.make({v: input.flag ? 1 : 2})}), result};
    return await owner.send(packet);
  }`,
  nestedSibling: `export async function run(owner, input) {
    const result = input.ready;
    const packet = {action: owner.wrap({
      nested: owner.make({v: input.flag ? 1 : 2}), sibling: owner.make({v: input.label})
    }), result};
    return await owner.send(packet);
  }`,
  separateLookup: `export async function run(owner, input) {
    const result = input.ready;
    const value = owner.make({v: input.flag ? 1 : 2});
    const packet = {action: owner.wrap({nested: value}), result};
    return await owner.send(packet);
  }`,
  afterAwait: `export async function run(owner, input) {
    const result = await input.ready;
    return ${argument(inner)};
  }`,
  caught: `export function run(owner, input) {
    const result = input.ready;
    try { return ${argument(inner)}; } catch (error) { return input.fail(error); }
  }`,
  observedChild: `export async function run(owner, input) {
    const result = await input.ready;
    const action = ${inner};
    input.expose(action);
    return ${argument('action')};
  }`,
  threeLevels: `export async function run(owner, input) {
    const result = await input.ready;
    return ${argument(`{ meta: { handler: ${inner}, label: input.label } }`)};
  }`,
  arrayChild: `export async function run(owner, input) {
    const result = await input.ready;
    return ${argument(`[${firstTrack}, input.label]`)};
  }`,
  arrayParent: `export async function run(owner, input) {
    const result = await input.ready;
    return ${argument(`[{ track: ${firstTrack}, label: input.label }]`)};
  }`,
};

async function observe(run, name, present, failing) {
  const events = [];
  const failure = {};
  const id = {};
  const mark = event => {
    events.push(event);
    if (events.length === failing) throw failure;
  };
  const worker = { push(value) {
    assert.equal(this, worker);
    assert.equal(value, id);
    mark('callback');
    return 'tracked';
  }};
  const invoke = function(params) {
    assert.equal(this, owner);
    assert.equal(params.result, id);
    mark('send');
    return params;
  };
  let readCallee = false;
  let exposed;
  let changed = false;
  function lookup(name) {
    const version = changed ? 'late' : 'early';
    mark('get ' + name);
    return function (value) {
      assert.equal(this, owner);
      mark(name + ' ' + version);
      return value;
    };
  }
  const owner = {
    get send() { mark('callee'); readCallee = true; return invoke; },
    get make() { return lookup('make'); },
    get wrap() { return lookup('wrap'); },
  };
  let next = 0;
  const input = {
    get ready() { mark('ready'); return id; },
    get flag() { mark('flag'); changed = true; return present[0]; },
    get label() { mark('label'); return 'label'; },
    getTracker() {
      assert.equal(this, input);
      mark('tracker');
      if (readCallee) Object.defineProperty(owner, 'send', { value() { assert.fail('callee read again'); } });
      return present[next++] ? function(callback) {
        mark('track');
        return callback(worker);
      } : undefined;
    },
    expose(action) {
      assert.equal(this, input);
      mark('expose');
      assert.deepEqual(Object.keys(action), ['onClick', 'track']);
      exposed = action;
    },
    ack(value) { assert.equal(this, input); assert.equal(value, id); mark('click'); },
    fail(error) { assert.equal(this, input); assert.equal(error, failure); mark('catch'); return failure; },
  };
  try {
    const result = await run(owner, input);
    if (result === failure) return { events, completion: 'caught' };
    assert.equal(result.result, id);
    if (['nestedLookup', 'nestedSibling', 'separateLookup'].includes(name))
      return { events, completion: 'return', action: result.action };
    if (name === 'arrayChild' || name === 'arrayParent') {
      assert.ok(Array.isArray(result.action));
      return { events, completion: 'return', action: result.action, track: result.track };
    }
    const action = name === 'threeLevels' ? result.action.meta.handler : result.action;
    if (name === 'observedChild') assert.equal(action, exposed);
    action.onClick();
    return { events, completion: 'return', tracks: [action.track, result.track], fields: Object.keys(action) };
  } catch (error) {
    assert.equal(error, failure);
    return { events, completion: 'throw' };
  }
}

async function checkLiteralSnapshots(directory) {
  const dependency = join(directory, 'snapshot-dependency.mjs');
  writeFileSync(dependency, 'export let value; export function setValue(next) { value = next; }');
  const dependencyUrl = pathToFileURL(dependency).href;
  const { setValue } = await import(dependencyUrl);
  // Node supplies the live binding and getter effects. The emitted ArkTS
  // must independently retain the lazy import spelling when it was present.
  const load = async text => {
    const adapted = text.replace(/^import (?:lazy )?\{ value \} from ['"]\.\/snapshot-dependency\.mjs['"];$/m,
      `import { value } from ${JSON.stringify(dependencyUrl)};`);
    return (await import('data:text/javascript;base64,' + Buffer.from(adapted).toString('base64'))).read;
  };
  const observeSnapshot = async (read, failure) => {
    const events = [];
    const thrown = {};
    const event = (name, value) => {
      events.push(name);
      if (name === failure) throw thrown;
      return value;
    };
    const initial = {}, marker = {}, later = {};
    let reads = 0;
    setValue({ get inner() {
      const suffix = reads++ ? 'Again' : '';
      return event('read' + suffix, { get item() { return event('item' + suffix, 7); } });
    } });
    const input = {
      get initial() { return event('initial', initial); },
      async prepare() { return event('prepare'); },
      get marker() { return event('marker', marker); },
      get later() { return event('later', later); },
      get tail() { return event('tail', 42); },
    };
    const result = await read(input);
    if (result.error === undefined) return { result, events };
    assert.equal(result.error, thrown);
    const checkpoint = [initial, marker, later].indexOf(result.checkpoint);
    assert.notEqual(checkpoint, -1);
    return { checkpoint, events };
  };

  const variants = {
    arrayInObject: [true, '{flag: 1, values: [value.inner.item], tail: input.tail}'],
    objectInArray: [true, '[{flag: 1, item: value.inner.item}, input.tail]'],
    multipleReads: [true, '{values: [value.inner.item, value.inner.item], tail: input.tail}'],
    differentSnapshots: [true, '{flag: 1, values: [value.inner.item], tail: (checkpoint = input.later, input.tail)}'],
    eager: [false, '{flag: 1, item: value.inner.item, tail: input.tail}'],
  };
  let cases = 0;
  for (const [name, [lazy, literal]] of Object.entries(variants)) {
    const source = `import ${lazy ? 'lazy ' : ''}{ value } from './snapshot-dependency.mjs';
      export async function read(input) {
        let checkpoint = input.initial;
        try {
          await input.prepare();
          checkpoint = input.marker;
          return { result: ${literal} };
        } catch (error) {
          return { checkpoint, error };
        }
      }`;
    const input = join(directory, name + '.ts');
    writeFileSync(input, source);
    const original = await load(source);
    for (const level of [0, 1, 2]) {
      const output = join(directory, name + '-O' + level);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=ts', '--target-api-version=18',
        `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--debug-artifacts', '--workers', '8']);
      const records = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8')).records;
      const record = records.find(record => record.source_status !== 2);
      assert.equal(record.source_status, 0, JSON.stringify({ name, level, failure: record.source_failure }));
      const text = readFileSync(join(output, record.source), 'utf8');
      assert.equal(text.includes('import lazy '), lazy);
      const actual = await load(text);
      const failures = [null, 'prepare', 'marker', 'read', 'item', 'tail'];
      if (name === 'differentSnapshots') failures.push('later');
      if (name === 'multipleReads') failures.push('readAgain', 'itemAgain');
      for (const fail of failures) {
        assert.deepEqual(await observeSnapshot(actual, fail), await observeSnapshot(original, fail));
        ++cases;
      }
    }
  }
  return cases;
}

async function checkSeparateFieldSaves(directory) {
  const source = `import lazy { binding } from './binding.mjs';
    import { service } from './service.mjs';
    export class Runner {
      static async run(input) {
        let connection = null;
        let row = input.data;
        try {
          const packet = { p: store.get(binding.v) ?? 0, nested: { row: row.v?.a ?? 1, final: row.last } };
          connection = service.open();
          const answer = await connection.run(JSON.stringify(packet));
          return answer?.result ?? 0;
        } catch (error) {
          input.log(error);
          return { checkpoint: undefined, error };
        } finally {
          input.finished(undefined);
          connection?.close();
        }
      }
    }`;
  const load = text => new Function('binding', 'service', 'store',
    text.replace(/^\s*import [^\n]+$/gm, '')
      .replace('export class Runner', 'class Runner')
      .replace(/^export \{ Runner as Runner \};$/m, '') + '\nreturn Runner;');
  const original = load(source);
  const observe = async (make, failure) => {
    const events = [];
    const thrown = {};
    const mark = (name, value) => {
      events.push(name);
      if (name === failure) throw thrown;
      return value;
    };
    const connection = {
      async run(packet) {
        assert.equal(this, connection);
        assert.deepEqual(JSON.parse(packet), { p: 0, nested: { row: 7, final: 3 } });
        return mark('run', { get result() { return mark('result', 5); } });
      },
      close() { assert.equal(this, connection); mark('close'); },
    };
    const input = {
      get data() { return { v: { a: 7 }, get last() { return mark('last', 3); } }; },
      finished(value) { assert.equal(value, undefined); mark('finished'); },
      log(error) { assert.equal(error, thrown); mark('catch'); },
    };
    const result = await make({ v: 0 }, { open() { return mark('open', connection); } },
      { get() { return mark('get', null); } }).run(input);
    if (result?.error) {
      assert.equal(result.error, thrown);
      assert.equal(result.checkpoint, undefined);
      return { events, caught: true };
    }
    return { events, result };
  };
  const input = join(directory, 'separate-field-saves.ts');
  writeFileSync(input, source);
  let cases = 0;
  for (const level of [0, 1, 2]) {
    const output = join(directory, 'separate-field-saves-O' + level);
    const abc = output + '.abc';
    execFileSync(compiler, ['--module', '--merge-abc', '--extension=ts', '--target-api-version=18',
      `--opt-level=${level}`, `--output=${abc}`, input]);
    execFileSync(engine, [abc, output, '--debug-artifacts', '--workers', '8']);
    const records = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8')).records;
    const record = records.find(record => record.source_status !== 2);
    assert.equal(record.source_status, 0, JSON.stringify({ level, record }));
    const actual = load(readFileSync(join(output, record.source), 'utf8'));
    for (const failure of [null, 'get', 'last', 'open', 'run', 'result']) {
      assert.deepEqual(await observe(actual, failure), await observe(original, failure));
      ++cases;
    }
  }
  return cases;
}

async function checkCompletedArguments(directory) {
  const handlers = [
    'return error.code;',
    `const code = String(error.result || error.code || "unknown");
     sink.trace(JSON.stringify({code, message: error.message ?? ""}));
     return code;`,
  ];
  const observe = async (run, failed, input, fault) => {
    const events = [];
    const failure = {code: 'thrown'};
    const mark = (name, value) => {
      events.push(name);
      if (events.length === fault) throw failure;
      return value;
    };
    const answer = {
      get error() { return mark('error', failed ? details : undefined); },
      get session() { return mark('session', 'session'); },
      get cookies() { return mark('cookies', input ? [input] : undefined); },
    };
    const details = {
      code: 'response',
      get result() { return mark('result', input ? 42 : undefined); },
      get status() { return mark('status', 17); },
      get extInfo() { return mark('info', {get url() { return mark('url', input); }}); },
      get message() { return mark('message', 'details'); },
      get reason() { return mark('reason', 'reason'); },
    };
    const service = {
      get load() { return mark('load getter', async function () {
        assert.equal(this, service);
        return mark('load', answer);
      }); },
      get update() { return mark('update getter', async function (session, cookies) {
        assert.equal(this, service);
        assert.equal(session, 'session');
        assert.deepEqual(cookies, input ? [input] : []);
        return mark('update', input !== 'false');
      }); },
      get user() { return mark('user getter', function () {
        assert.equal(this, service);
        return mark('user', input ? 6 : null);
      }); },
    };
    function sink(...args) { mark(['sink', args]); }
    Object.defineProperty(sink, 'trace', { get() { return mark('trace getter', function (payload) {
      assert.equal(this, sink);
      mark(['trace', JSON.parse(payload)]);
    }); } });
    const callback = code => mark(['callback', code], input !== 'false');
    try { return { events, value: await run(service, sink, callback) }; }
    catch (error) { assert.equal(error, failure); return { events, thrown: true }; }
  };
  const load = async source => (await import('data:text/javascript;base64,' + Buffer.from(source).toString('base64'))).run;
  let cases = 0;
  for (const [index, handler] of handlers.entries()) {
    const source = `export async function run(service, sink, callback) {
      try {
        const answer = await service.load();
        if (answer.error) {
          const code = String(answer.error.result || answer.error.status);
          if (callback && callback(code)) {
            const url = Object.keys(answer.error.extInfo).includes("url") && answer.error.extInfo.url || undefined;
            sink(url && url.length > 0 ? url : "base", code, answer.error.message, answer.error.reason);
          }
          throw answer.error;
        }
        const id = await service.update(answer.session, answer.cookies ?? []);
        sink.trace(JSON.stringify({status: id ? "success" : "fail", id: service.user() ?? -1}));
        return "ok";
      } catch (error) { ${handler} }
    }`;
    const original = await load(source);
    const input = join(directory, `completed-arguments-${index}.js`);
    writeFileSync(input, source);
    for (const api of [13, 24]) for (const level of [0, 1, 2]) {
      const output = join(directory, `completed-arguments-${index}-${api}-O${level}`);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', `--target-api-version=${api}`,
        `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--debug-artifacts', '--workers', '8']);
      const records = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8')).records;
      const record = records.find(record => record.source_status !== 2);
      assert.equal(record.source_status, 0, JSON.stringify({ index, api, level, record }));
      const actual = await load(readFileSync(join(output, record.source), 'utf8'));
      for (const failed of [false, true]) for (const value of ['', 'true', 'false']) {
        const expected = await observe(original, failed, value, 0);
        for (let fault = 0; fault <= expected.events.length; ++fault) {
          assert.deepEqual(await observe(actual, failed, value, fault), await observe(original, failed, value, fault));
          ++cases;
        }
      }
    }
  }
  return cases;
}

function checkGuardedFieldSelections(directory) {
  const condition = 'split.enabled() ? mode.styles.PINNED : mode.styles.DEFAULT';
  const observe = (text, scenario) => {
    const { early, spacing, style, compact, fault } = scenario;
    const trace = [];
    const mark = (event, value) => {
      trace.push(event);
      if (event === fault) throw new Error('injected');
      return value;
    };
    const receiver = {
      get send() {
        return mark('send getter', function (fields) {
          assert.equal(this, receiver);
          mark(['send', fields]);
        });
      },
    };
    const owner = { getAction() { return mark('receiver', receiver); } };
    const input = {
      get message() {
        // Any callee read after the first field would invoke the wrong method.
        Object.defineProperty(receiver, 'send', { value() { assert.fail('callee was read again'); } });
        return mark('message', 'ready');
      },
      get timeout() { return mark('timeout', null); },
      get spacing() { return mark('spacing', spacing); },
      get style() { return mark('style', style); },
      get a() { return mark('fallback input', 3); },
    };
    const mode = { get styles() {
      return mark('styles', {
        get PINNED() { return mark('pinned', 5); },
        get DEFAULT() { return mark('default', 9); },
      });
    } };
    const split = { enabled() { return mark('split', compact); } };
    const logger = {
      warn(context, message) {
        assert.equal(context, 'delivery');
        assert.match(message, /^failed: /);
        const reason = message.includes('before initialization') ? 'TDZ' : message;
        mark(['catch', reason]);
      },
      fallback(fields) { mark(['fallback', fields.value]); },
    };
    let initialized = false;
    const init = deliver => {
      assert.equal(initialized, false);
      if (early) deliver(owner, input);
      initialized = true;
      return 80;
    };
    const load = new Function('mode', 'split', 'logger', 'cfg', 'init',
      text.replace(/^import [^\n]+$/gm, '')
        .replace('export const deliver', 'const deliver')
        .replace(/^export \{ deliver as deliver \};$/m, '') + '\nreturn deliver;');
    const deliver = load(mode, split, logger, {}, init);
    assert.equal(initialized, true);
    if (!early) deliver(owner, input);
    return trace;
  };
  let cases = 0;
  for (const [label, fallback, levels] of [
    ['checkedField', '7', [0, 1, 2]],
    ['sharedFallback', condition, [1, 2]],
  ]) {
    const source = `import mode from "./mode.mjs";
      import { split } from "./screen.mjs";
      import logger from "./log.mjs";
      import cfg, { init } from "./cfg.mjs";
      const helper = (input) => logger.fallback({value: input.a ?? K});
      export const deliver = (target, input) => {
        try {
          target.getAction().send({message: input.message, timeout: input.timeout ?? 1500,
            spacing: input.spacing ?? K, style: input.style ?? (${fallback})});
        } catch (error) {
          logger.warn("delivery", "failed: [" + error.message + "]");
          helper(input);
        }
      };
      const K = init(deliver);`.replace(/^ +(?=import)/gm, '');
    const input = join(directory, label + '.ts');
    writeFileSync(input, source);
    for (const level of levels) {
      const output = join(directory, `${label}-O${level}`);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=ts', '--target-api-version=24',
        `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--debug-artifacts', '--workers', '8']);
      const records = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8')).records;
      const record = records.find(record => record.source_status !== 2);
      assert.equal(record.source_status, 0, JSON.stringify({ label, level, record }));
      const actual = readFileSync(join(output, record.source), 'utf8');
      for (const early of [false, true]) for (const spacing of [null, 0])
        for (const style of [null, undefined, 0]) for (const compact of [false, true]) {
          const scenario = { early, spacing, style, compact };
          const original = observe(source, scenario);
          if (early && spacing === null) {
            assert.ok(original.some(item => Array.isArray(item) && item[0] === 'catch' && item[1] === 'TDZ'));
            assert.ok(!original.includes('style'));
          }
          if (style === 0) assert.ok(!original.includes('split'));
          assert.deepEqual(observe(actual, scenario), original);
          ++cases;
          for (const fault of original.filter(event => typeof event === 'string' && event !== 'fallback input')) {
            const injected = { ...scenario, fault };
            assert.deepEqual(observe(actual, injected), observe(source, injected));
            ++cases;
          }
        }
    }
  }
  return cases;
}

async function checkRetainedLiteralFields(directory) {
  const build = (mode, fields, differentSnapshots = false) => `export ${mode === 'sync' ? '' : 'async '}function run(receiver, p, input) {
      ${differentSnapshots ? 'let checkpoint = input.checkpoint;' : ''}
      const timestamp = input.now, session = {id: input.session?.value ?? 0};
      const eventInfo = {name: input.eventName || "none", note: input.note?.value, status: input.status ?? 0};
      try {
        ${mode === 'afterAwait' ? 'await input.ready;' : ''}
        return ${mode === 'sync' ? '' : 'await '}receiver.finish(${fields});
      } catch (error) {
        return input.fail(error, eventInfo${differentSnapshots ? ', checkpoint' : ''});
      }
    }`;
  const user = 'p.getInstance().tracker()?.getUserId()';
  const nested = value => `{type: p.type, uploadInfo: {userId: ${value}, timestamp, flag: false, session},
    eventInfo, time: timestamp, extra: {source: input.source ?? "fallback"}}`;
  const inputCases = {
    retainedBeforeCall: build('returnAwait', nested(user)),
    retainedAfterAwait: build('afterAwait', nested('p.getInstance().tracker()?.[input.key]()')),
    retainedInFlatArgument: build('sync', `{type: p.type, userId: ${user}, timestamp, flag: false, session,
      eventInfo, time: timestamp, source: input.source ?? "fallback"}`),
    differentCatchSnapshots: build('returnAwait', nested(user).replace('timestamp, flag',
      'timestamp: (checkpoint = input.next, timestamp), flag'), true),
  };
  const observeLiteral = async (run, present, fault) => {
    const events = [];
    const thrown = {};
    const token = {};
    const mark = (name, value) => {
      events.push(name);
      if (name === fault) throw thrown;
      return value;
    };
    const receiver = {get finish() {
      return mark('callee', function (options) {
        assert.equal(this, receiver);
        mark('invoke');
        assert.equal(options.eventInfo.note, present ? token : undefined);
        return fault === 'reject' ? Promise.reject(thrown) : options;
      });
    }};
    const tracker = {getUserId() { assert.equal(this, tracker); return mark('userId', 16); }};
    const instance = {tracker() { assert.equal(this, instance); return mark('tracker', present ? tracker : null); }};
    const p = {
      get type() {
        Object.defineProperty(receiver, 'finish', {value() { assert.fail('callee read again'); }});
        return mark('type', 'report');
      },
      getInstance() { assert.equal(this, p); return mark('instance', instance); },
    };
    const input = {
      get now() { return mark('now', 7); },
      get session() { return mark('session', {get value() { return mark('sessionId', 'session'); }}); },
      get eventName() { return mark('name', present ? 'name' : ''); },
      get note() { return mark('note', present ? {get value() { return mark('note value', token); }} : null); },
      get status() { return mark('status', 8); },
      get key() { return mark('key', 'getUserId'); },
      get source() { return mark('source', present ? 'origin' : undefined); },
      get ready() { return mark('ready', Promise.resolve()); },
      get checkpoint() { return mark('checkpoint', 'initial'); },
      get next() { return mark('next', 'updated'); },
      fail(error, eventInfo, checkpoint) {
        assert.equal(error, thrown);
        assert.equal(eventInfo.note, present ? token : undefined);
        events.push('catch');
        return {eventInfo, checkpoint};
      },
    };
    try { return {events, result: await run(receiver, p, input)}; }
    catch (error) { assert.equal(error, thrown); return {events, threw: true}; }
  };
  let cases = 0;
  for (const [name, source] of Object.entries(inputCases)) {
    const input = join(directory, name + '.js');
    writeFileSync(input, source);
    const original = (await import('data:text/javascript;base64,' + Buffer.from(source).toString('base64'))).run;
    for (const level of [0, 1, 2]) {
      const output = join(directory, `${name}-O${level}`), abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--target-api-version=18',
        `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--debug-artifacts', '--workers', '8']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(item => item.source_status !== 2);
      if (name === 'differentCatchSnapshots') {
        assert.equal(record.source_approximate, true);
        assert.equal((await observeLiteral(original, true, 'userId')).result.checkpoint, 'initial');
        assert.equal((await observeLiteral(original, true, 'source')).result.checkpoint, 'updated');
      } else assert.equal(record.source_status, 0, JSON.stringify({name, level, failure: record.source_failure}));
      const actual = (await import(pathToFileURL(join(output, record.source ?? record.approximate_source)))).run;
      for (const present of [false, true]) {
        const {events} = await observeLiteral(original, present, undefined);
        for (const fault of [undefined, ...events, 'reject']) {
          assert.deepEqual(await observeLiteral(actual, present, fault), await observeLiteral(original, present, fault),
            `${name}/O${level}/${present}/${fault}`);
          ++cases;
        }
      }
    }
  }
  return cases;
}

async function checkComposedCatchFieldPrefixes(directory) {
  const variants = {
    compound: '{length: input.size, offset: (offset += input.step)}',
    reordered: '{offset: (offset += input.step), length: input.size}',
    nested: '{child: {length: input.size, offset: (offset += input.step)}}',
    branch: '{length: input.size, offset: (offset += input.test ? input.yes : input.no)}',
    array: '[input.size, (offset += input.step)]',
  };
  const observe = async (run, choose, fail) => {
    const trace = [];
    const failure = {};
    const mark = (event, result) => {
      trace.push(event);
      if (event === fail) throw failure;
      return result;
    };
    const state = {get fd() { return mark('fd', 3); }};
    const write = function(fd, value, fields) {
      assert.equal(this, owner);
      trace.push({fd, value, fields, keys: Object.keys(fields)});
      return mark('call', 41);
    };
    const owner = {get write() { return mark('callee', write); }};
    const step = {valueOf() { return mark('coercion', 11); }};
    const input = {
      open() { return mark('open', state); },
      get table() { return mark('table', owner); },
      read() { return mark('read', 5); },
      get size() { return mark('size', 7); },
      get step() { return mark('step', step); },
      get test() { return mark('test', choose); },
      get yes() { return mark('yes', step); },
      get no() { return mark('no', 13); },
      caught(saved, error) {
        assert.equal(error, failure);
        assert.ok(saved === state || saved === undefined);
        return mark('catch', saved === state ? 'opened' : 'unopened');
      },
      later() { return mark('later', Promise.resolve()); },
      close(saved) { assert.ok(saved === undefined || saved === state); mark('close'); },
    };
    try { return {result: await run(input), trace}; } catch (error) {
      assert.equal(error, failure);
      return {rejected: true, trace};
    }
  };
  let cases = 0;
  for (const [name, literal] of Object.entries(variants)) {
    const action = `state = input.open();
        input.table.write(state.fd, input.read(), ${literal});`;
    for (const useFinally of [false, true]) {
      const source = useFinally ?
        `export async function run(input) {
          let state, offset = 0;
          try {
            try { ${action} return offset; } catch (exception) { input.caught(state, exception); }
            await input.later();
          } finally { input.close(state); }
        }` :
        `export function run(input) {
          let state, offset = 0;
          try { ${action} return offset; }
          catch (exception) { return input.caught(state, exception); }
        }`;
      const path = join(directory, `catch-prefix-${name}-${useFinally}.js`);
      writeFileSync(path, source);
      const original = (await import('data:text/javascript;base64,' + Buffer.from(source).toString('base64'))).run;
      for (const optimization of [0, 1, 2]) {
        const output = join(directory, `catch-prefix-${name}-${useFinally}-O${optimization}`);
        const abc = output + '.abc';
        execFileSync(compiler, ['--module', '--merge-abc', '--target-api-version=24',
          `--opt-level=${optimization}`, `--output=${abc}`, path]);
        execFileSync(engine, [abc, output, '--debug-artifacts', '--workers', '8']);
        const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
        const record = records.find(item => item.source_status !== 2);
        assert.equal(record.source_status, 0, JSON.stringify({name, useFinally, optimization, record}));
        const actual = (await import(pathToFileURL(join(output, record.source)))).run;
        for (const choose of [false, true]) {
          for (const fail of [undefined, 'open', 'table', 'callee', 'fd', 'read', 'size',
            'step', 'test', 'yes', 'no', 'coercion', 'call']) {
            assert.deepEqual(await observe(actual, choose, fail), await observe(original, choose, fail),
              `${name}/${useFinally}/O${optimization}/${choose}/${fail}`);
            ++cases;
          }
        }
      }
    }
  }
  return cases;
}

async function checkNativeFieldsBeforeReference(directory) {
  const dependency = join(directory, 'native-field-support.mjs');
  writeFileSync(dependency, `export let wrap, element, leaf;
    export function configure(next) { ({wrap, element, leaf} = next); }`);
  const url = pathToFileURL(dependency).href;
  const {configure} = await import(url);
  const load = async text => {
    const adapted = text.replaceAll(/(['"])\.\/native-field-support\.mjs\1/g, JSON.stringify(url));
    assert.notEqual(adapted, text);
    return (await import('data:text/javascript;base64,' + Buffer.from(adapted).toString('base64'))).setup;
  };
  const observe = (setup, ready, replace, fault) => {
    const trace = [];
    const token = {};
    const event = (label, value) => {
      trace.push(label);
      if (trace.length === fault) throw token;
      return value;
    };
    const owner = {get append() {
      return event('get append', function(arg) {
        assert.equal(this, owner);
        return event('append', arg);
      });
    }};
    const item = {
      get tag() { return event('tag', 'first'); },
      get value() { return event('value', 'last'); },
    };
    const state = {
      get theme() {
        if (replace) Object.defineProperty(owner, 'append', {value: () => assert.fail('callee read again')});
        return event('theme', 'initial');
      },
      get item() { return event('item', item); },
    };
    const element = {};
    configure({element, leaf: (type, data) => {
      assert.equal(type, element);
      return event('leaf', data);
    }, wrap: (type, data) => {
      assert.equal(type, element);
      assert.ok(Array.isArray(data.children));
      return event('wrap', data);
    }});
    const flags = {
      get ready() { return event('ready', ready); },
      get name() { return event('name', 'selected'); },
    };
    const fail = error => { assert.equal(error, token); trace.push('catch'); return 'caught'; };
    try {
      return {trace, value: setup(owner, state, 'fallback', fail)(flags)};
    } catch (error) {
      assert.equal(error, token);
      return {trace, value: 'thrown'};
    }
  };
  const last = 'leaf(element, {tag: state.item.value, label: "".concat(flags.ready ? flags.name : style)})';
  const first = 'leaf(element, {tag: state.item.tag})';
  let cases = 0;
  for (const [name, contents, caught] of [
    ['native-field-array-one', last, true],
    ['native-field-array-two', `${first}, ${last}`, true],
    ['native-field-array-normal', `${first}, ${last}`, false],
  ]) {
    const source = `import {wrap, element, leaf} from './native-field-support.mjs';
      export function setup(owner, state, style, fail) {
        return function render(flags) {
          ${caught ? 'try {' : ''} return owner.append({node: wrap(element, {
            state: state.theme, children: [${contents}]
          })}); ${caught ? '} catch (error) { return fail(error); }' : ''}
        };
      }`;
    const input = join(directory, name + '.js');
    writeFileSync(input, source);
    const expected = await load(source);
    for (const level of [0, 1, 2]) {
      const output = join(directory, name + '-O' + level);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=18',
        `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--debug-artifacts', '--workers', '8']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const modules = records.filter(row => row.source_status !== 2);
      assert.equal(modules.length, 1, `${name}/O${level}`);
      const [record] = modules;
      assert.equal(record.source_complete, true, `${name}/O${level} ${JSON.stringify(record.source_failure)}`);
      const actual = await load(readFileSync(join(output, record.source), 'utf8'));
      for (const ready of [false, true]) for (const replace of [false, true]) {
        const {trace} = observe(expected, ready, replace, -1);
        assert.equal(trace[0], 'get append');
        assert.equal(trace.at(-1), 'append');
        assert.equal(trace.includes('name'), ready);
        for (let fault = 0; fault <= trace.length; ++fault) {
          assert.deepEqual(observe(actual, ready, replace, fault), observe(expected, ready, replace, fault),
            `${name}/O${level}/${ready}/${replace}/${fault}`);
          ++cases;
        }
      }
    }
  }
  return cases;
}

async function checkRetainedIndexedSelections(directory) {
  const dependency = join(directory, 'indexed-literal-dependency.mjs');
  writeFileSync(dependency, `
    export const Image = 'image', Text = 'text', View = 'view';
    export let create;
    export function setCreate(next) { create = next; }
  `);
  const url = pathToFileURL(dependency).href;
  const { setCreate } = await import(url);
  const load = async source => {
    const text = source.replaceAll('./indexed-literal-dependency.mjs', url);
    return (await import('data:text/javascript,' + encodeURIComponent(text))).run;
  };
  const first = 'flag ? create(Image, {src: "left"}) : create(Image, {src: "right"})';
  const middle = 'create(Text, flag && options.text ? {className: "message", children: "on"} : {className: "message"})';
  const last = 'create(View, {click: () => flag})';
  const variants = [
    ['indexed-first', [first, middle, last], true],
    ['indexed-middle', ['create(View, {id: 1})', first, middle, last], true],
    ['indexed-outside-catch', [first, middle, last], false],
  ];

  function observe(run, flag, text, fail, protectIndex) {
    const fault = {};
    let events = '', sequence = 0, inheritedWrites = 0;
    const event = label => {
      events += label + ';';
      if (++sequence === fail) throw fault;
    };
    setCreate(function(tag, properties) {
      assert.equal(this, undefined);
      event('create ' + (properties.src ?? properties.className ?? tag));
      if (properties.click) {
        event('callback');
        assert.equal(properties.click(), flag);
      }
      if (Array.isArray(properties.children)) {
        for (let index = 0; index < properties.children.length; ++index) {
          const descriptor = Object.getOwnPropertyDescriptor(properties.children, index);
          assert.ok(descriptor?.writable && descriptor.enumerable && descriptor.configurable);
        }
      }
      return { tag, properties };
    });
    const options = { get text() { event('text'); return text; } };
    const previous = Object.getOwnPropertyDescriptor(Array.prototype, '0');
    let completion, value;
    if (protectIndex) Object.defineProperty(Array.prototype, '0', {
      configurable: true,
      set() { ++inheritedWrites; },
    });
    try {
      const result = run(flag, options);
      completion = result === fault ? 'catch' : 'return';
      value = result === fault ? undefined : JSON.stringify(result);
    } catch (error) {
      assert.equal(error, fault);
      completion = 'throw';
    } finally {
      if (protectIndex) {
        if (previous) Object.defineProperty(Array.prototype, '0', previous);
        else delete Array.prototype[0];
      }
    }
    assert.equal(inheritedWrites, 0);
    return { events, value, completion, sequence };
  }

  let comparisons = 0;
  for (const [name, fields, caught] of variants) {
    const source = `import { create, Image, Text, View } from './indexed-literal-dependency.mjs';
      export function run(flag, options) {
        ${caught ? 'try {' : ''}
          return create(View, {className: "errorpage", children: [${fields.join(', ')}]});
        ${caught ? '} catch (error) { return error; }' : ''}
      }`;
    const original = await load(source);
    const input = join(directory, name + '.js');
    writeFileSync(input, source);
    for (const level of [0, 1, 2]) {
      const output = join(directory, name + '-O' + level);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=18',
        `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--debug-artifacts', '--workers', '8']);
      const { records } = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const modules = records.filter(row => row.source_status !== 2);
      assert.equal(modules.length, 1, `${name}/O${level}`);
      const [record] = modules;
      assert.ok(record?.source_complete, `${name}/O${level} ${JSON.stringify(record?.source_failure)}`);
      const actual = await load(readFileSync(join(output, record.source), 'utf8'));
      for (const flag of [false, true]) for (const text of [false, true]) {
        const expected = observe(original, flag, text, 0, true);
        assert.equal(expected.completion, 'return');
        assert.equal(expected.events.includes('text;'), flag);
        assert.equal(expected.events.includes('create left;'), flag);
        assert.equal(expected.events.includes('create right;'), !flag);
        for (let fail = 0; fail <= expected.sequence; ++fail) {
          const observation = observe(original, flag, text, fail, true);
          if (fail) assert.equal(observation.completion, caught ? 'catch' : 'throw');
          assert.deepEqual(observe(actual, flag, text, fail, true), observation,
            `${name}/O${level}/${flag}/${text}/${fail}`);
          ++comparisons;
        }
      }
    }
  }
  return comparisons;
}

async function checkWrappedRetainedFields(directory) {
  const left = 'tick({base: 1, id: row?.left() ?? "", nested: {q: options?.before() ?? ""}}, mode)';
  const right = 'tick({base: 3, value: row?.right() || "", nested: {z: options?.end() || false}}, mode)';
  const variants = [
    ['siblingObjects', left, true],
    ['wrappedSiblings', `tick(tick(${left}, row), extra)`, true],
    ['withoutHandler', left, false],
  ];
  const observe = (setup, present, mode, failure) => {
    const events = [];
    const thrown = {};
    const step = (name, value) => {
      events.push(name);
      if (events.length === failure) throw thrown;
      return value;
    };
    const owner = {get send() {
      return step('callee', function (message) {
        assert.equal(this, owner);
        return step('send', message);
      });
    }};
    const row = present ? {
      left() { assert.equal(this, row); return step('left', null); },
      right() { assert.equal(this, row); return step('right', 0); },
    } : null;
    const options = present ? {
      before() { assert.equal(this, options); return step('before', mode ? 7 : undefined); },
      end() { assert.equal(this, options); return step('end', mode); },
    } : null;
    const tick = (...args) => {
      Object.defineProperty(owner, 'send', {value() { assert.fail('callee was looked up twice'); }});
      return step('tick', args.map(arg => [row, options].includes(arg) ? 'input' : arg));
    };
    const fail = error => {
      assert.equal(error, thrown);
      events.push('catch');
      return 'caught';
    };
    try {
      return {events, value: setup(owner, tick, options, fail)(row, mode, 11)};
    } catch (error) {
      assert.equal(error, thrown);
      return {events, value: 'threw'};
    }
  };
  let cases = 0;
  for (const [name, first, caught] of variants) {
    const call = `return owner.send({fixed: 27, ready: mode ? true : false,
      data: tick(${first}, ${right}, options)});`;
    const source = `export function setup(owner, tick, options, fail) {
      return function run(row, mode, extra) {
        ${caught ? `try { ${call} } catch (error) { return fail(error); }` : call}
      };
    }`;
    const input = join(directory, name + '.js');
    writeFileSync(input, source);
    const original = (await import('data:text/javascript;base64,' + Buffer.from(source).toString('base64'))).setup;
    for (const level of [0, 1, 2]) {
      const output = join(directory, name + '-O' + level);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=18',
        `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--debug-artifacts', '--workers', '8']);
      const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = manifest.records.find(row => row.source_status !== 2);
      assert.ok(record?.source_complete, JSON.stringify({ name, level, failure: record?.source_failure }));
      const actual = (await import(pathToFileURL(join(output, record.source)))).setup;
      for (const present of [false, true]) for (const mode of [false, true]) {
        const expected = observe(original, present, mode, 0);
        assert.equal(expected.events[0], 'callee');
        assert.equal(expected.events.at(-1), 'send');
        for (let failure = 0; failure <= expected.events.length; ++failure) {
          assert.deepEqual(observe(actual, present, mode, failure), observe(original, present, mode, failure),
            `${name}/O${level}/${present}/${mode}/${failure}`);
          ++cases;
        }
      }
    }
  }
  return cases;
}

async function checkSavedFieldReferences(directory) {
  const first = 'source[api.key(data.part)](source[api.key(data.inner)].tail())';
  const second = 'source[api.key(data.first)](source[api.key(data.second)](source[api.key(data.third)]()), 0)';
  const empty = '(api.marker, undefined)';
  // These O2 fixtures retain the inner read until its arguments can be
  // proved. The repaired call then supplies the first test of a field.
  const tests = [
    ['singleTest', `api.value(${first})`, ''],
    ['sharedFallback', second, ` || api.eq(item, ${empty})`],
    ['sharedContinuation', `api.value(${first}, null)`, ` && api.eq(item, ${empty})`],
  ];
  const observe = (run, state, failureAt) => {
    const events = [];
    const error = {};
    const step = (event, value) => {
      events.push(event);
      if (events.length === failureAt) throw error;
      return value;
    };
    const selected = state === 'null' ? null : state === 'undefined' ? undefined : {
      get result() { return step('read selected property', 41); },
    };
    const changed = () => assert.fail('member read moved after its argument');
    const child = { tail() {
      assert.equal(this, child);
      return step('invoke tail', selected);
    }};
    const source = {
      get part() { return step('read part', function (value) {
        assert.equal(this, source);
        return step('invoke part', value);
      }); },
      get inner() {
        Object.defineProperty(source, 'part', {value: changed});
        return step('read inner', child);
      },
      get first() { return step('read first member', function (value) {
        assert.equal(this, source);
        return step('invoke first member', value);
      }); },
      get second() {
        Object.defineProperty(source, 'first', {value: changed});
        return step('read second member', function (value) {
          assert.equal(this, source);
          return step('invoke second member', value);
        });
      },
      get third() { return step('read third member', function () {
        assert.equal(this, source);
        return step('invoke third member', selected);
      }); },
    };
    const api = {
      get emit() { return step('read emit', function (firstArgument, object) {
        assert.equal(this, api);
        assert.equal(firstArgument, 'first');
        assert.deepEqual(Object.keys(object), ['first', 'result', 'last']);
        return step('invoke emit', object);
      }); },
      first() {
        Object.defineProperty(api, 'emit', {value: changed});
        return step('first argument', 'first');
      },
      value(value) {
        assert.equal(this, api);
        return step('invoke value', value);
      },
      eq(value, other) {
        assert.equal(this, api);
        return step('compare', value === other);
      },
      key(name) {
        assert.equal(this, api);
        return step('key ' + name, name);
      },
      get marker() { return step('read marker'); },
      caught(thrown) {
        assert.equal(this, api);
        if (thrown !== error && !(thrown instanceof TypeError)) throw thrown;
        return step('caught', thrown === error ? 'caught' : 'TypeError');
      },
    };
    const data = {
      part: 'part', inner: 'inner', first: 'first', second: 'second', third: 'third', result: 'result',
      get before() { return step('first field', 1); },
      get finish() { return step('last field', 2); },
    };
    try {
      return {events, result: run(api, source, data)};
    } catch (thrown) {
      if (thrown !== error) throw thrown;
      return {events, result: 'thrown'};
    }
  };
  let cases = 0;
  for (const optimization of [1, 2]) for (const [name, nested, suffix] of tests) {
    const choice = `api.eq((item = ${nested}), null)${suffix} ? ${empty} : item[api.key(data.result)]`;
    const calculation = `api.eq((saved = ${choice}), null) || api.eq(saved, ${empty}) ? ${empty} : saved`;
    const source = `export function run(api, source, data) { let item, saved;
      try { return api.emit(api.first(), {first: data.before, result: ${calculation}, last: data.finish}); }
      catch (error) { return api.caught(error); }
    }`;
    const path = join(directory, `saved-field-${name}.js`);
    const out = join(directory, `saved-field-${name}-O${optimization}`);
    const abc = out + '.abc';
    writeFileSync(path, source);
    const original = (await import('data:text/javascript;base64,' + Buffer.from(source).toString('base64'))).run;
    execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=24',
      `--opt-level=${optimization}`, `--output=${abc}`, path]);
    execFileSync(engine, [abc, out, '--debug-artifacts', '--workers', '8']);
    const {records} = JSON.parse(readFileSync(join(out, 'manifest.json'), 'utf8'));
    const record = records.find(row => row.source_status !== 2);
    assert.ok(record?.source_complete, `${name} ${JSON.stringify(record?.source_failure)}`);
    const recovered = (await import(pathToFileURL(join(out, record.source)))).run;
    for (const state of ['value', 'null', 'undefined']) {
      const normal = observe(original, state, 0);
      assert.equal(normal.events[0], 'read emit');
      for (let fault = 0; fault <= normal.events.length; ++fault) {
        assert.deepEqual(observe(recovered, state, fault), observe(original, state, fault), `${name}/${state}/${fault}`);
        ++cases;
      }
    }
  }
  return cases;
}

async function checkNestedFieldCallArguments(directory) {
  const moduleName = 'nested-field-formatters.mjs';
  const dependency = 'export let formatters; export function setFormatters(value) { formatters = value; }';
  const dependencyPath = join(directory, moduleName);
  writeFileSync(dependencyPath, dependency);
  const {setFormatters} = await import(pathToFileURL(dependencyPath));
  const cases = [
    {name: 'named', effect: true},
    {name: 'computed', computed: true, capture: true},
    {name: 'import', computed: true, imported: true, effect: true},
    {name: 'wrapped', capture: true, wrapped: true, effect: true},
  ];
  const observe = (run, install, capture, state, fault) => {
    const events = [];
    const failure = new Error('nested field call');
    const at = (event, result) => {
      events.push(event);
      if (events.length === fault) throw failure;
      return result;
    };
    const data = {get count() { return at('read count', 5); }};
    let emitChanged = false, formatChanged = false;
    const input = {get item() {
      formatChanged = true;
      return at('read item', state === 'null' ? null : state === 'undefined' ? undefined : data);
    }};
    const formatter = receiver => {
      const member = formatChanged ? 'replacement' : 'original';
      return at('lookup format ' + member, function (value, suffix) {
        assert.equal(this, receiver);
        return at('call format ' + member, (value ?? 0) + suffix);
      });
    };
    const formatters = {get formatValue() { return formatter(formatters); }};
    const api = {
      first: 'item', second: 'count', emitKey: 'emit', format: 'formatValue',
      get emit() {
        const member = emitChanged ? 'replacement' : 'original';
        return at('lookup emit ' + member, function (object) {
          assert.equal(this, api);
          assert.deepEqual(Object.keys(object), ['classId', 'count']);
          return at('call emit ' + member, object);
        });
      },
      get classId() { emitChanged = true; return at('read classId', 3); },
      get formatValue() { return formatter(api); },
      get noise() { return at('read discarded value'); },
      get suffix() { return at('read suffix', 7); },
      key(key) { assert.equal(this, api); return at('key ' + key, key); },
      eq(a, b) { assert.equal(this, api); return at('compare null', a === b); },
      ne(a, b) { assert.equal(this, api); return at('compare undefined', a !== b); },
      fail(error) { assert.equal(error, failure); events.push('catch'); return 'caught'; },
    };
    install(formatters);
    return {value: capture ? run(api)(input) : run(api, input), events};
  };
  let checked = 0;
  for (const {name, computed, capture, effect, imported, wrapped} of cases) {
    const emit = computed ? 'api[api.key(api.emitKey)]' : 'api.emit';
    const empty = effect ? '(api.noise, undefined)' : 'undefined';
    const format = imported ? 'formatters[api.key(api.format)]' : 'api.formatValue';
    const selected = `api.eq(candidate = input[api.key(api.first)], null) || !api.ne(candidate, ${empty})
      ? ${empty} : candidate[api.key(api.second)]`;
    const formatted = `${format}(${selected}, api.suffix)`;
    const argument = `{classId: api.classId, count: ${wrapped ? `"n=" + (${formatted} * 2)` : formatted}}`;
    const exportName = capture ? 'build' : 'run';
    const prefix = imported ? `import { formatters } from "./${moduleName}";\n` : '';
    const wrap = statement => {
      const body = `try { let candidate; ${statement} } catch (error) { return api.fail(error); }`;
      return prefix + (capture ? `export function build(api) { return function run(input) { ${body} }; }` :
        `export function run(api, input) { ${body} }`);
    };
    const source = wrap(`return ${emit}(${argument});`);
    const input = join(directory, `nested-field-call-${name}.js`);
    writeFileSync(input, source);
    const load = async (text, kind) => {
      const path = join(directory, `nested-field-call-${name}-${kind}.mjs`);
      writeFileSync(path, text);
      return (await import(pathToFileURL(path)))[exportName];
    };
    const original = await load(source, 'original');
    const moved = await load(wrap(`const object = ${argument}; return ${emit}(object);`), 'moved');
    assert.notDeepEqual(observe(moved, setFormatters, capture, 'value', 0),
      observe(original, setFormatters, capture, 'value', 0), name);
    for (const opt of [0, 1, 2]) {
      const label = `nested-field-call-${name}-O${opt}`;
      const out = join(directory, label), abc = out + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=24',
        `--opt-level=${opt}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, out, '--debug-artifacts', '--workers', '8']);
      const {records} = JSON.parse(readFileSync(join(out, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      assert.ok(record?.source_complete, `${label} ${JSON.stringify(record?.source_failure)}`);
      const path = join(out, record.source);
      const restoredDependency = join(dirname(path), moduleName);
      writeFileSync(restoredDependency, dependency);
      const install = (await import(pathToFileURL(restoredDependency))).setFormatters;
      const recovered = (await import(pathToFileURL(path)))[exportName];
      for (const state of ['value', 'null', 'undefined']) {
        const {events} = observe(original, setFormatters, capture, state, 0);
        for (let fault = 0; fault <= events.length; ++fault) {
          assert.deepEqual(observe(recovered, install, capture, state, fault),
            observe(original, setFormatters, capture, state, fault), `${label}/${state}/${fault}`);
          ++checked;
        }
      }
    }
  }
  return checked;
}


async function checkOptionalFieldCallResults(directory) {
  const field = 'map?.get(row.phoneNumbers ?? "")?.value ?? ""';
  const object = '{id: "phoneNumbers", message: ' + field + '}';
  const protectedRun = body => 'export function run(list, map, row) { try { ' + body +
    ' } catch (error) { return error; } }';
  const variants = [
    ['protected', protectedRun('return list.push(' + object + ');'), [0, 1, 2]],
    ['async', 'export async function run(list, input, row, debug) {' +
      ' const map = await input(); debug(map?.size); return list.push(' + object + '); }', [0, 1, 2]],
    ['retained', protectedRun('const item = ' + object + '; return list.push(item);'), [0, 1, 2]],
  ];
  const load = async text => (await import('data:text/javascript;base64,' + Buffer.from(text).toString('base64'))).run;
  const observe = async (run, name, state, fault) => {
    const events = [];
    const marker = new Error('nested call result');
    const event = (name, result) => {
      events.push(name);
      if (events.length === fault) throw marker;
      return result;
    };
    const saved = {get value() {
      return event('read value', state === 'no value' ? undefined : state === 'false' ? false : 'value');
    }};
    const map = state === 'no map' ? null : {
      get size() { return event('read size', 1); },
      get get() {
        return event('get method', function (key) {
          assert.equal(this, map);
          assert.equal(key, state === 'no key' ? '' : 'key');
          return event('invoke method', state === 'no result' ? null : saved);
        });
      },
    };
    const list = {get push() {
      return event('get push', function (value) {
        assert.equal(this, list);
        assert.deepEqual(Object.keys(value), ['id', 'message']);
        assert.deepEqual(Object.getOwnPropertyDescriptor(value, 'message'), {
          value: value.message, writable: true, enumerable: true, configurable: true,
        });
        return event('invoke push', value);
      });
    }};
    const row = {get phoneNumbers() {
      Object.defineProperty(map, 'get', {value() { assert.fail('method evaluated after its argument'); }});
      return event('read key', state === 'no key' ? null : 'key');
    }};
    try {
      const result = await (name === 'async'
        ? run(list, () => event('input', map), row, size => event('debug', size))
        : run(list, map, row));
      return {events, completion: result === marker ? 'caught' : result};
    } catch (error) {
      assert.equal(error, marker);
      return {events, completion: 'thrown'};
    }
  };
  let checked = 0;
  for (const [name, source, options] of variants) {
    const js = join(directory, 'optional-field-result-' + name + '.js');
    writeFileSync(js, source);
    const original = await load(source);
    for (const opt of options) {
      const output = join(directory, 'optional-field-result-' + name + '-O' + opt);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=24',
        '--opt-level=' + opt, '--output=' + abc, js]);
      execFileSync(engine, [abc, output, '--debug-artifacts', '--workers', '8']);
      const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = manifest.records.find(record => record.source_status !== 2);
      assert.equal(record.source_status, 0, JSON.stringify({name, opt, failure: record.source_failure}));
      const recovered = (await import(pathToFileURL(join(output, record.source)))).run;
      for (const state of ['value', 'no map', 'no result', 'no key', 'no value', 'false']) {
        const originalRun = await observe(original, name, state, 0);
        for (let fault = 0; fault <= originalRun.events.length; ++fault) {
          assert.deepEqual(await observe(recovered, name, state, fault), await observe(original, name, state, fault),
            JSON.stringify({name, opt, state, fault}));
          ++checked;
        }
      }
    }
  }
  const [before, after] = await Promise.all([load(variants[0][1]), load(variants[2][1])]);
  assert.notDeepEqual(await observe(before, 'protected', 'value', 0), await observe(after, 'retained', 'value', 0));
  return checked;
}

async function checkRetainedConstructionReads(directory) {
  const object = '{desc: data?.desc ?? "", end: data?.end ?? ""}';
  const cases = {
    object: `return {result: api.emit({topic: ${object} ?? api.fallback()})};`,
    array: 'return {result: api.emit({topic: [data?.desc ?? "", data?.end ?? ""] ?? api.fallback()})};',
    protected: `try { return api.emit({topic: ${object} ?? api.fallback()}); }
      catch (error) { return api.caught(error); }`,
    explicit: `let value; return api.emit({topic: (value = ${object},
      value === null || value === undefined ? api.fallback() : value)});`,
    dynamic: 'return api.emit({topic: data?.desc ?? api.fallback(), end: data?.end ?? ""});',
    observed: `const value = {desc: null, end: null};
      value.desc = data?.desc ?? ""; api.observe(value);
      value.end = data?.end ?? ""; return api.emit({topic: value ?? api.fallback()});`,
  };
  const load = async source =>
    (await import(`data:text/javascript;base64,${Buffer.from(source).toString('base64')}`)).run;
  const observe = async (run, state, fault) => {
    const events = [];
    const marker = new Error('field fault');
    const step = (event, value) => {
      events.push(event);
      if (fault === events.length) throw marker;
      return value;
    };
    const api = {
      get emit() {
        step('get emit');
        return function (value) {
          assert.equal(this, api);
          return step('call emit', value);
        };
      },
      fallback() { return step('fallback', 'fallback'); },
      observe(value) { return step(['observe', value.desc, value.end]); },
      caught(error) { assert.equal(error, marker); return step('caught', 'caught'); },
    };
    const data = state === 'null' ? null : {
      get desc() { return step('get desc', state === 'value' ? 'description' : undefined); },
      get end() { return step('get end', 'end'); },
    };
    try {
      return {events, value: await run(api, data)};
    } catch (error) {
      assert.equal(error, marker);
      return {events, threw: true};
    }
  };
  let checked = 0;
  for (const [name, body] of Object.entries(cases)) {
    const source = `export async function run(api, data) { ${body} }`;
    const input = join(directory, `retained-construction-${name}.js`);
    writeFileSync(input, source);
    const original = await load(source);
    for (const opt of [0, 1, 2]) {
      const output = join(directory, `retained-construction-${name}-O${opt}`);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=24',
        `--opt-level=${opt}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--debug-artifacts', '--workers', '8']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      assert.ok(record?.source_complete, `${name}/O${opt} ${JSON.stringify(record?.source_failure)}`);
      const recovered = await load(readFileSync(join(output, record.source), 'utf8'));
      for (const state of ['null', 'undefined', 'value']) {
        const {events} = await observe(original, state, 0);
        for (let fault = 0; fault <= events.length; ++fault) {
          assert.deepEqual(await observe(recovered, state, fault), await observe(original, state, fault),
            `${name}/O${opt}/${state}/${fault}`);
          ++checked;
        }
      }
    }
  }
  return checked;
}

async function checkSelectedArrayFields(directory) {
  const variants = {
    protected: `try {
      return hooks.write({ id: 1, first: hooks.first, values: take ? [...items, hooks.tail] : items });
    } catch (error) { return hooks.caught(error); }`,
    afterAwait: `try {
      await hooks.ready();
      return await hooks.write({ id: 1, first: hooks.first, values: take ? [...items, hooks.tail] : [hooks.other, ...items] });
    } catch (error) { return hooks.caught(error); }`,
    retained: `const values = take ? [...items, hooks.tail] : items;
    hooks.observe(values);
    try {
      return hooks.write({ id: 1, first: hooks.first, values });
    } catch (error) { return hooks.caught(error); }`,
  };
  async function observe(run, take, fault) {
    const events = [];
    const error = new Error('event fault');
    const note = (event, value) => {
      events.push(event);
      if (event === fault) throw error;
      return value;
    };
    let observed;
    let reads = 0;
    const items = {
      get [Symbol.iterator]() {
        return note('iterator get', function() {
          assert.equal(this, items);
          note('iterator call');
          let next = 0;
          return { next() { return note('iterator next', { value: 5, done: next++ !== 0 }); } };
        });
      },
    };
    const hooks = {
      get write() {
        assert.equal(++reads, 1);
        return note('get write', function(record) {
          assert.equal(this, hooks);
          assert.deepEqual(Object.keys(record), ['id', 'first', 'values']);
          assert.equal(record.id, 1);
          assert.equal(record.first, 2);
          if (observed) assert.equal(record.values, observed);
          return note('call write', record.values === items ? 'original iterable' : record.values);
        });
      },
      get first() { return note('first', 2); },
      get tail() {
        if (reads) Object.defineProperty(hooks, 'write', { value() { assert.fail('reloaded method'); } });
        return note('tail', 3);
      },
      get other() { return note('other', 4); },
      ready() { return note('ready'); },
      observe(value) { observed = value; note('observe'); },
      caught(exception) { assert.equal(exception, error); return note('caught', 'caught'); },
    };
    try { return { events, result: await run(hooks, items, take) }; }
    catch (exception) {
      assert.equal(exception, error);
      return { events, result: 'thrown' };
    }
  }
  let checked = 0;
  for (const [name, body] of Object.entries(variants)) {
    const input = join(directory, `selected-array-${name}.mjs`);
    const kind = name === 'afterAwait' ? 'async ' : '';
    writeFileSync(input, `export ${kind}function run(hooks, items, take) { ${body} }`);
    const original = (await import(pathToFileURL(input))).run;
    for (const api of [18, 24]) for (const opt of [0, 1, 2]) {
      const output = join(directory, `selected-array-${name}-${api}-O${opt}`);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', `--target-api-version=${api}`,
        `--opt-level=${opt}`, '--output=' + abc, input]);
      execFileSync(engine, [abc, output, '--debug-artifacts', '--workers', '8']);
      const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = manifest.records.find(row => row.source_status !== 2);
      assert.equal(record.source_complete, true, JSON.stringify({ name, api, opt, failure: record.source_failure }));
      const recovered = (await import(pathToFileURL(join(output, record.source)))).run;
      for (const take of [false, true]) {
        const { events } = await observe(original, take);
        for (const fault of ['', ...new Set(events)]) {
          assert.deepEqual(await observe(recovered, take, fault), await observe(original, take, fault),
            JSON.stringify({ name, api, opt, take, fault }));
          ++checked;
        }
      }
    }
  }
  return checked;
}

const directory = mkdtempSync(join(tmpdir(), 'abcd-nested-literal-fields-'));
try {
  const selectedArrayFields = await checkSelectedArrayFields(directory);
  const retainedConstructionReads = await checkRetainedConstructionReads(directory);
  const composedCatchPrefixes = await checkComposedCatchFieldPrefixes(directory);
  let cases = 0;
  for (const [name, source] of Object.entries(variants)) {
    const input = join(directory, name + '.js');
    writeFileSync(input, source);
    const original = (await import('data:text/javascript;base64,' + Buffer.from(source).toString('base64'))).run;
    for (const level of [0, 1, 2]) {
      const output = join(directory, name + '-O' + level);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=18',
        `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--debug-artifacts', '--workers', '8']);
      const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = manifest.records.find(record => record.source_status !== 2);
      assert.equal(record.source_status, 0, JSON.stringify({ name, level, failure: record.source_failure }));
      const actual = (await import(pathToFileURL(join(output, record.source)))).run;
      for (const present of [[false, false], [true, true], [true, false], [false, true]]) {
        const expected = await observe(original, name, present, -1);
        assert.deepEqual(await observe(actual, name, present, -1), expected);
        ++cases;
        for (let fail = 1; fail <= expected.events.length; ++fail) {
          assert.deepEqual(await observe(actual, name, present, fail), await observe(original, name, present, fail));
          ++cases;
        }
      }
    }
  }
  console.log(JSON.stringify({ cases, selectedArrayFields, composedCatchPrefixes, retainedConstructionReads, snapshotCases: await checkLiteralSnapshots(directory),
    separateSaveCases: await checkSeparateFieldSaves(directory),
    completedArgumentCases: await checkCompletedArguments(directory),
    guardedFieldCases: checkGuardedFieldSelections(directory),
    retainedFields: await checkRetainedLiteralFields(directory),
    nativeFieldReferenceCases: await checkNativeFieldsBeforeReference(directory),
    retainedIndexedCases: await checkRetainedIndexedSelections(directory),
    wrappedRetainedFieldCases: await checkWrappedRetainedFields(directory),
    savedFieldReferenceCases: await checkSavedFieldReferences(directory),
    nestedFieldCallArgumentCases: await checkNestedFieldCallArguments(directory),
    optionalFieldCallResultCases: await checkOptionalFieldCallResults(directory) }));
} finally {
  rmSync(directory, { recursive: true, force: true });
}
