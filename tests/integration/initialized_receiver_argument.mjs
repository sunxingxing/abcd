// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const [engine, compiler] = process.argv.slice(2);
const work = mkdtempSync(join(process.cwd(), 'abcd-initialized-receiver-'));
const fixtures = [
  ['assignment', 'super(); this.callback = () => { this.title = api.emit(this?.first?.second); };'],
  ['return', 'super(); this.callback = () => api.emit(this?.first?.second?.third);'],
  ['before_super', 'super(() => api.emit(this?.first?.second));'],
  ['super_call', 'super(); super.observe(api);', true],
  ['super_computed_call', 'super(); super[17](api);', true],
  ['super_store', 'super(); super.observe = api;', true],
  ['super_computed_store', 'super(); super[17] = api;', true],
];
const load = source => import(`data:text/javascript,${encodeURIComponent(source)}`);

function recover(name, opt) {
  const output = join(work, `${name}-O${opt}`);
  const abc = output + '.abc';
  execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=17',
    `--record-name=${name}`, `--opt-level=${opt}`, `--output=${abc}`, join(work, name + '.js')]);
  execFileSync(engine, [abc, output, '--value-source', '--language-source', '--debug-artifacts', '--workers', '8']);
  const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
  const record = records.find(row => row.planned_source?.endsWith(`/${name}.mjs`));
  assert.ok(record, output);
  return {record, output};
}

function observe(extend, depth, fail) {
  const events = [];
  const token = {};
  const event = (label, value) => {
    events.push(label);
    if (label === fail) throw token;
    return value;
  };
  class Base {
    get first() {
      // A later argument getter can replace the callee already acquired.
      Object.defineProperty(api, 'emit', {value() { return event('replacement', -1); }});
      return event('first', depth < 1 ? null : {
        get second() {
          return event('second', depth < 2 ? undefined : {
            label: 23,
            get third() { return event('third', 29); },
          });
        },
      });
    }
    set title(value) { event('set title', value); this.saved = value; }
  }
  const api = {get emit() {
    return event('get emit', function(value) {
      assert.equal(this, api);
      return event('invoke', typeof value === 'object' ? value.label : value);
    });
  }};
  const instance = new (extend(Base))(api);
  let result;
  try { result = instance.callback.call({first: 'foreign receiver'}); }
  catch (error) { assert.equal(error, token); result = 'threw'; }
  return {events, result, saved: instance.saved};
}

function observeSuper(extend, replacement, fail) {
  const events = [];
  const fault = {};
  const argument = {};
  let receiver;
  const event = label => {
    events.push(label);
    if (label === fail) throw fault;
  };
  class Base {
    constructor() { receiver = this; event('construct'); }
  }
  const View = extend(Base);
  const home = replacement ? Object.create(Base.prototype) : Base.prototype;
  const owner = replacement ? 'replacement' : 'base';
  for (const key of ['observe', '17']) {
    Object.defineProperty(home, key, {
      get() {
        assert.equal(this, receiver);
        event(`get ${owner}/${key}`);
        return function(value) {
          assert.equal(this, receiver);
          assert.equal(value, argument);
          event('call');
        };
      },
      set(value) {
        assert.equal(this, receiver);
        assert.equal(value, argument);
        event(`set ${owner}/${key}`);
      },
    });
  }
  if (replacement) Object.setPrototypeOf(View.prototype, home);
  try {
    const value = new View(argument);
    assert.equal(value, receiver);
    return {events, threw: false};
  } catch (error) {
    assert.equal(error, fault);
    return {events, threw: true};
  }
}

const checkedArguments = [
  ['checked_sync', '() => service.use(this)', ['receiver']],
  ['checked_async', 'async () => service.use(this)', ['receiver']],
  ['checked_await', 'async () => await service.use(this)', ['receiver']],
  ['checked_nested', 'async () => other(service.use(this))', ['receiver']],
  ['checked_trailing', 'async () => service.use(this, key)', ['receiver', 'key']],
  ['checked_leading', 'async () => service.use(other(key), this)', ['key', 'receiver']],
  ['checked_leading_sync', '() => service.use(other(key), this)', ['key', 'receiver']],
  ['checked_repeated', 'async () => service.use(this, this)', ['receiver', 'receiver']],
  ['checked_caught', 'async () => { try { return service.use(this); } catch (error) { return other(error); } }',
    ['receiver']],
];

async function observeChecked(make, expectedArgs, fail, invokeEarly) {
  const events = [];
  const token = {};
  const key = {};
  let callback, early, instance;
  const event = (label, value) => {
    events.push(label);
    if (label === fail) throw token;
    return value;
  };
  const classify = error => {
    if (error === token) return 'token';
    assert.ok(error instanceof ReferenceError, String(error));
    return 'ReferenceError';
  };
  const invoke = async fn => {
    try { return await fn.call({}); }
    catch (error) { return classify(error); }
  };
  class Base {
    constructor(received, supplied) {
      assert.equal(received, key);
      assert.equal(typeof supplied, 'function');
      callback = supplied;
      event('base');
      if (invokeEarly) early = invoke(supplied);
      event('base-end');
    }
  }
  const installGetter = () => Object.defineProperty(service, 'use', {
    configurable: true,
    get() {
      return event('get', function (...args) {
        assert.equal(this, service);
        assert.ok(instance, 'the method cannot run before super commits');
        assert.deepEqual(args, expectedArgs.map(arg => arg === 'key' ? key : instance));
        return event('call', 37);
      });
    },
  });
  const service = {};
  installGetter();
  const other = value => {
    if (value === key) {
      Object.defineProperty(service, 'use', { value() { return event('replacement', -1); } });
      return event('argument', value);
    }
    if (value === token || value instanceof ReferenceError)
      return event('catch', classify(value));
    return event('outer', value);
  };
  instance = new (make(Base, () => service, key, other))();
  const earlyResult = await early;
  installGetter();
  const lateResult = await invoke(callback);
  return {events, earlyResult, lateResult};
}

const receiverCalls = [
  ['receiver_call', 'return this.transform(data, this.msgId ?? -1);'],
  ['receiver_linear', 'return this.transform(data, this.msgId);'],
  ['receiver_split', 'if (data < 0) return this.msgId; return this.transform(data, this.msgId ?? -1);'],
  ['receiver_join', 'if (data < 0) observe(this); return this.transform(data, this.msgId ?? -1);'],
  ['receiver_catch', 'try { observe(this); } catch (error) { observe(error); } ' +
    'return this.transform(data, this.msgId ?? -1);'],
  ['receiver_nested', 'return this.transform(api.prepare(data), this.msgId ?? -1);'],
  ['receiver_dominates', 'observe(this); if (data < 0) return this.msgId; ' +
    'return this.transform(data, this.msgId ?? -1);'],
  ['receiver_async', 'return await this.transform(data, this.msgId ?? -1);', true],
];

async function observeReceiverCall(extend, data, message, fail) {
  const events = [];
  const fault = {};
  let callback, instance, early;
  const event = (label, value) => {
    events.push(label);
    if (label === fail) throw fault;
    return value;
  };
  const invoke = async () => {
    try { return await callback.call(Object.create(null), data); }
    catch (error) {
      if (error === fault) return 'fault';
      assert.ok(error instanceof ReferenceError, String(error));
      return 'ReferenceError';
    }
  };
  class Base {
    constructor(options) {
      callback = options.onRecvData;
      early = invoke();
    }
    get transform() {
      assert.equal(this, instance);
      return event('lookup', function(value, msgId) {
        assert.equal(this, instance);
        return event('call', [value, msgId]);
      });
    }
    get msgId() {
      assert.equal(this, instance);
      Object.defineProperty(this, 'transform', {
        value() { return event('replacement'); },
      });
      return event('msgId', message);
    }
  }
  const observe = value => {
    if (value instanceof ReferenceError) return event('caught receiver');
    if (value === fault) return event('caught fault');
    assert.equal(value, instance);
    return event('observe receiver');
  };
  const api = {prepare(value) { return event('argument', value + 1); }};
  instance = new (extend(Base, observe, api))();
  const earlyResult = await early;
  const earlyEvents = events.splice(0);
  return {earlyResult, earlyEvents, lateResult: await invoke(), events};
}

let comparisons = 0;
let superComparisons = 0;
let checkedComparisons = 0;
let receiverCallComparisons = 0;
try {
  for (const [name, body, implicitSuper] of fixtures) {
    const source = `export function extend(Base) {
      return class Box extends Base { constructor(api) { ${body} } };
    }`;
    const input = join(work, name + '.js');
    writeFileSync(input, source);
    const {extend: original} = await load(source);
    for (const opt of [0, 1, 2]) {
      const {record, output} = recover(name, opt);
      if (name === 'before_super') {
        class Base { constructor(callback) { callback(); } }
        let lookedUp = false;
        const api = {get emit() { lookedUp = true; return () => assert.fail('argument must throw first'); }};
        assert.throws(() => new (original(Base))(api), ReferenceError);
        assert.equal(lookedUp, true);
        assert.equal(record.source_status, 5, output);
        const text = readFileSync(join(output, record.approximate_source), 'utf8');
        assert.match(text, /APPROXIMATE.*Reflect\.apply/);
        const {extend} = await load(text);
        lookedUp = false;
        assert.throws(() => new (extend(Base))(api), ReferenceError);
        assert.equal(lookedUp, true);
        continue;
      }
      assert.equal(record.source_complete, true, `${output}: ${JSON.stringify(record.source_failure)}`);
      const {extend: recovered} = await load(readFileSync(join(output, record.source), 'utf8'));
      if (implicitSuper) {
        for (const replacement of [false, true]) {
          const {events} = observeSuper(original, replacement);
          for (const fail of [undefined, ...events]) {
            assert.deepEqual(observeSuper(recovered, replacement, fail),
              observeSuper(original, replacement, fail), `${name}/O${opt}/${replacement}/${fail}`);
            ++superComparisons;
          }
        }
        continue;
      }
      for (const depth of [0, 1, 2]) {
        const {events} = observe(original, depth);
        assert.deepEqual(events.slice(0, 2), ['get emit', 'first']);
        for (const fail of [undefined, ...events]) {
          assert.deepEqual(observe(recovered, depth, fail), observe(original, depth, fail),
            `${name}/O${opt}/${depth}/${fail}`);
          ++comparisons;
        }
      }
    }
  }
  for (const [name, callback, expectedArgs] of checkedArguments) {
    const source = `export function make(Base, get, key, other) {
      let service = get();
      return class Request extends Base { constructor() { super(key, ${callback}); } };
    }`;
    const input = join(work, name + '.js');
    writeFileSync(input, source);
    const {make: original} = await load(source);
    for (const opt of [0, 1, 2]) {
      const {record, output} = recover(name, opt);
      assert.equal(record.source_complete, true, `${output}: ${JSON.stringify(record.source_failure)}`);
      const recoveredSource = readFileSync(join(output, record.source), 'utf8');
      const {make: recovered} = await load(recoveredSource);
      for (const invokeEarly of [false, true]) {
        const {events} = await observeChecked(original, expectedArgs, undefined, invokeEarly);
        for (const fail of [undefined, ...new Set(events.filter(event => !event.startsWith('base')))]) {
          assert.deepEqual(await observeChecked(recovered, expectedArgs, fail, invokeEarly),
            await observeChecked(original, expectedArgs, fail, invokeEarly),
            `${name}/O${opt}/${invokeEarly}/${fail}`);
          ++checkedComparisons;
        }
      }
    }
  }
  for (const [name, body, isAsync] of receiverCalls) {
    const source = `export function extend(Base, observe, api) {
      return class Box extends Base { constructor() {
        super({onRecvData: ${isAsync ? 'async ' : ''}(data) => { ${body} }});
      } };
    }`;
    writeFileSync(join(work, name + '.js'), source);
    const {extend: original} = await load(source);
    for (const opt of [0, 1, 2]) {
      const {record, output} = recover(name, opt);
      assert.equal(record.source_complete, true, `${output}: ${JSON.stringify(record.source_failure)}`);
      const {extend: recovered} = await load(readFileSync(join(output, record.source), 'utf8'));
      for (const data of [-1, 2]) for (const message of [null, 31]) {
        const expected = await observeReceiverCall(original, data, message);
        assert.equal(expected.earlyResult, 'ReferenceError');
        assert.deepEqual(expected.earlyEvents, name === 'receiver_catch' ? ['caught receiver'] : []);
        assert.ok(!expected.events.includes('replacement'));
        if (expected.events.includes('call'))
          assert.ok(expected.events.indexOf('lookup') < expected.events.indexOf('msgId'));
        for (const fail of [undefined, ...new Set([...expected.earlyEvents, ...expected.events])]) {
          assert.deepEqual(await observeReceiverCall(recovered, data, message, fail),
            await observeReceiverCall(original, data, message, fail), `${name}/O${opt}/${data}/${message}/${fail}`);
          ++receiverCallComparisons;
        }
      }
    }
  }
  for (const [name, argument] of [
    ['receiverField', 'take ? {} : {amount: this.first}'],
    ['nestedReceiverField', '[{choice: take ? {} : {amount: -this.first}}, this.last]'],
    ['ordinaryField', 'take ? {} : {amount: api.first}'],
  ]) {
    const source = `export function extend(Base) {
      return class extends Base {
        constructor(api) {
          super();
          this.callback = take => {
            for (const item of api.items) item();
            api.emit(${argument});
          };
        }
      };
    }`;
    writeFileSync(join(work, name + '.js'), source);
    const {extend} = await load(source);
    const trace = (factory, take, fail) => {
      const events = [];
      const mark = key => {
        events.push(key);
        if (fail === key) throw key;
        return 7;
      };
      class Base {
        get first() {
          Object.defineProperty(api, 'emit', {value() { mark('replacement'); }});
          return mark('first');
        }
        get last() { return mark('last'); }
      }
      const api = {
        items: [() => mark('item')],
        get first() { return mark('ordinary'); },
        get emit() {
          mark('lookup');
          return function(value) { events.push(this === api, value); mark('call'); };
        },
      };
      const Child = factory(Base);
      try { new Child(api).callback(take); }
      catch (error) { events.push('caught', error); }
      return events;
    };
    for (const opt of [0, 1, 2]) {
      const {record, output} = recover(name, opt);
      assert.ok(record.source_complete, JSON.stringify(record.source_failure));
      const {extend: recovered} = await load(readFileSync(join(output, record.source), 'utf8'));
      for (const take of [true, false])
        for (const fail of [undefined, 'item', 'lookup', 'first', 'ordinary', 'last', 'call']) {
          assert.deepEqual(trace(recovered, take, fail), trace(extend, take, fail), name);
          ++comparisons;
        }
    }
  }
  console.log(`Initialized receiver arguments: ${comparisons} behavioral comparisons`);
  console.log(`Implicit super receivers: ${superComparisons} behavioral comparisons`);
  console.log(`Pre-super receiver arguments: ${checkedComparisons} behavioral comparisons`);
  console.log(`Pre-super member calls: ${receiverCallComparisons} behavioral comparisons`);
} finally {
  rmSync(work, {recursive: true, force: true});
}
