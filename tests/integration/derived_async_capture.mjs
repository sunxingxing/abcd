// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, compiler] = process.argv.slice(2);
const directory = mkdtempSync(join(tmpdir(), 'abcd-derived-async-capture-'));
const base = `
export class Base {
  constructor(record, value) {
    record.push('super', value);
    if (value < 0) throw record[0];
    this.value = value;
  }
}
`;
const source = (body, state = '') => `${base}
export class Derived extends Base {
  constructor(record, schedule, value) {
    super(record, value);
    ${state}
    this.install = async () => { ${body} };
    record.push('installed', this.value);
  }
}
`;

function compile(name, level, code, api = 12) {
  const input = join(directory, `${name}.js`);
  const output = join(directory, `${name}-O${level}`);
  const abc = `${output}.abc`;
  writeFileSync(input, code);
  execFileSync(compiler, ['--module', '--merge-abc', `--target-api-version=${api}`,
    `--opt-level=${level}`, `--output=${abc}`, input]);
  execFileSync(engine, [abc, output, '--value-source', '--workers', '8']);
  const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
  const row = manifest.records.find(entry => entry.source_status !== 2);
  assert.ok(row, `${name}-O${level} has no source result`);
  return {row, output};
}

async function observe(Derived, value, reject) {
  const marker = new Error('marker');
  const log = [marker];
  let result;
  try {
    const receiver = new Derived(log, () => {
      log.push('schedule');
      return reject ? Promise.reject(marker) : Promise.resolve();
    }, value);
    Object.defineProperty(receiver, 'details', {
      get() {
        log.push('details');
        return value === 0 ? null : {name: 'detail'};
      },
    });
    const invoke = receiver.install;
    const pending = invoke();
    log.push('suspended');
    result = await pending;
    if (typeof result === 'function') result = result();
  } catch (error) {
    assert.equal(error, marker);
    result = 'original error';
  }
  return {log: log.slice(1), result};
}

async function observeSpread(Derived, fault) {
  const events = [];
  const marker = new Error(fault);
  function event(name, value) {
    events.push(name);
    if (fault === name) throw marker;
    return value;
  }
  const receiver = {
    get head() { return event('head', 1); },
    get tail() { return event('tail', 4); },
    async ready() {
      assert.equal(this, receiver);
      event('ready');
    },
    get values() {
      return event('get', {
        [Symbol.iterator]() {
          let index = 0;
          return event('iterator', {
            next() { return event('next', index++ ? {done: true} : {value: 2}); },
            return() { return event('close', {done: true}); },
          });
        },
      });
    },
    set values(value) { event('set', events.push(value)); },
  };
  let callback;
  assert.equal(new Derived(receiver, value => { callback = value; }), receiver);
  try {
    let result = await callback();
    if (typeof result === 'function') result = result();
    return [events, result === marker ? 'caught' : result];
  } catch (error) {
    assert.equal(error, marker);
    return [events, 'thrown'];
  }
}

const referenceSource = (argumentsSource, caught, suspend) => `
export class Base {
  constructor(engine, config) { this.engine = engine; this.config = config; }
}
export class Derived extends Base {
  constructor(engine, config, publish) {
    super(engine, config);
    this.install = ${suspend ? 'async ' : ''}() => {
      ${caught ? 'try {' : ''}
      ${suspend ? 'await ' : ''}this.engine.scene.load(${argumentsSource});
      ${caught ? '} catch (error) { this.config.onError(error); }' : ''}
      return this.config.value;
    };
    publish(this.install);
  }
}
`;

async function observeReference(Derived, fault) {
  const log = [];
  const marker = new Error(fault);
  const event = (label, value) => {
    log.push(label);
    if (label === fault) throw marker;
    return value;
  };
  const scene = {
    get load() {
      return event('lookup', function (...args) {
        assert.equal(this, scene);
        event('invoke');
        log.push(args);
        return fault === 'reject' ? Promise.reject(marker) : Promise.resolve();
      });
    },
  };
  const engine = {get scene() { return event('scene', scene); }};
  const config = {
    get width() {
      Object.defineProperty(scene, 'load', {value() { assert.fail('Repeated member lookup'); }});
      return event('width', 30);
    },
    get optional() { return event('optional', fault === 'retained' ? 4 : fault === 'undefined' ? undefined : null); },
    get height() { return event('height', 10); },
    get name() { return event('name', 'scene-name'); },
    get extra() { return event('extra', 42); },
    get value() { return event('result', 7); },
    onError(error) {
      assert.equal(this, config);
      assert.equal(error, marker);
      log.push('caught');
    },
  };
  let callback;
  const instance = new Derived(engine, config, value => { callback = value; });
  assert.equal(callback, instance.install);
  let result;
  try {
    result = await callback();
  } catch (error) {
    assert.equal(error, marker);
    result = 'original error';
  }
  return {log, result};
}

async function observeSelection(Item, enabled, inputKind, fault) {
  const events = [];
  const marker = new Error(fault);
  function event(name, value) {
    events.push(name);
    if (name === fault) throw marker;
    return value;
  }
  const target = {
    get outer() {
      return event('outer getter', function(value) {
        assert.equal(this, target);
        return event('outer call', value);
      });
    },
  };
  const payload = {get next() { return event('next', 8); }};
  const input = {
    get inner() {
      return event('inner getter', function(value) {
        assert.equal(this, input);
        event('inner call', value);
        return payload;
      });
    },
  };
  const state = {
    get enabled() {
      if (fault === 'replace') Object.defineProperty(target, 'outer', {
        configurable: true, value() { return event('replacement', -9); },
      });
      return event('enabled', enabled);
    },
    get input() { return event('input', inputKind === 'object' ? input : inputKind === 'null' ? null : undefined); },
    get method() { return event('method key', 'outer'); },
    get member() { return event('member key', 'inner'); },
  };
  const item = new Item(target, state);
  const update = item.update;
  const normalize = value => value === marker ? 'caught' : value === payload ? 'inner result' : value;
  try {
    const result = await update(async () => event('await', 7));
    return [events, normalize(result), normalize(item.selected)];
  } catch (error) {
    assert.equal(error, marker);
    return [events, 'thrown', normalize(item.selected)];
  }
}

async function checkSelectedReferences() {
  const named = 'this.selected = this.target.outer(this.state.enabled && this.state.input?.inner(result));';
  const bodies = [
    ['named', named],
    ['computed', 'this.selected = this.target[this.state.method](this.state.enabled && this.state.input?.[this.state.member](result));'],
    ['caught', `try { ${named} } catch (error) { return error; }`],
    ['loop', `for (let i = 0; i < 2; ++i) ${named}`],
    ['optional-chain', 'this.selected = this.target.outer(this.state.enabled && this.state.input?.inner(result)?.next);'],
  ];
  for (const [name, body] of bodies) {
    const code = `export class Item extends Object {
      constructor(target, state) {
        super();
        this.target = target;
        this.state = state;
        this.update = async (lookup) => {
          const result = await lookup();
          ${body}
          return this.selected;
        };
      }
    }`;
    const {Item: original} = await import(`data:text/javascript,${encodeURIComponent(code)}`);
    for (const api of [12, 18]) {
      // O2 puts the short-circuit and optional exits on the same phi. O0
      // emits a second result phi connected by a separate transfer.
      const label = `selection-${name}-api${api}`;
      const {row, output} = compile(label, 2, code, api);
      assert.ok(row.source_complete, `${label} ${JSON.stringify(row.source_failure)}`);
      const {Item: recovered} = await import(pathToFileURL(join(output, row.source)));
      for (const enabled of [false, 0, true]) for (const input of ['null', 'undefined', 'object'])
        for (const fault of ['', 'await', 'outer getter', 'enabled', 'input', 'method key', 'member key',
          'inner getter', 'inner call', 'next', 'outer call', 'replace'])
          assert.deepEqual(await observeSelection(recovered, enabled, input, fault),
            await observeSelection(original, enabled, input, fault), `${label} ${enabled} ${input} ${fault}`);
    }
  }
}

async function checkReceiverInSelectedLiteral() {
  const call = 'target.show(getContext(this), [{phoneNumberList: [this?.peerUserInfo?.phoneNum]}])';
  const bodies = [
    ['direct', `return ${call};`],
    ['await', `return await ${call};`],
    ['caught', `try { return await ${call}; } catch (error) { return error; }`],
  ];
  async function observe(Example, present, fault) {
    const events = [];
    const marker = new Error(fault);
    function step(name, value) {
      events.push(name);
      if (name === fault) throw marker;
      return value;
    }
    const target = {
      get show() {
        return step('lookup', function(context, [{phoneNumberList}]) {
          assert.equal(this, target);
          assert.equal(context, instance);
          step('call');
          return fault === 'rejection' ? Promise.reject(marker) : phoneNumberList;
        });
      },
    };
    const instance = new Example(target, context => {
      assert.equal(context, instance);
      Object.defineProperty(target, 'show', {value() { assert.fail('Repeated member lookup'); }});
      return step('context', context);
    });
    const info = {get phoneNum() { return step('number', '123'); }};
    Object.defineProperty(instance, 'peerUserInfo', {
      get() { return step('info', present ? info : null); },
    });
    const action = instance.action;
    try {
      const result = await action();
      return {events, result: result === marker ? 'caught' : result};
    } catch (error) {
      assert.equal(error, marker);
      return {events, result: 'rejected'};
    }
  }
  let comparisons = 0;
  for (const [name, body] of bodies) {
    const code = `export class Example extends Object {
      constructor(target, getContext) {
        super();
        this.action = async () => { ${body} };
      }
    }`;
    const {Example: original} = await import(`data:text/javascript,${encodeURIComponent(code)}`);
    for (const api of [12, 18]) for (const level of [0, 1, 2]) {
      const label = `receiver-in-literal-${name}-api${api}`;
      const {row, output} = compile(label, level, code, api);
      assert.ok(row.source_complete, `${label}/O${level} ${JSON.stringify(row.source_failure)}`);
      const {Example: recovered} = await import(pathToFileURL(join(output, row.source)));
      for (const present of [false, true]) {
        for (const fault of ['', 'lookup', 'context', 'info', 'number', 'call', 'rejection']) {
          assert.deepEqual(await observe(recovered, present, fault), await observe(original, present, fault),
            `${label}/O${level} present=${present} fault=${fault}`);
          ++comparisons;
        }
      }
    }
  }
  return comparisons;
}

async function checkRenewedCaptureFrames() {
  async function observe(Collector, length, fault) {
    const events = [];
    const marker = new Error('loop observer');
    const instance = new Collector(7, function () {
      assert.equal(this, instance);
      events.push('finish');
      return fault === 'finish' ? Promise.reject(marker) : Promise.resolve();
    }, function (error) {
      assert.equal(this, instance);
      assert.equal(error, marker);
      events.push('caught');
      return this.saved;
    });
    const values = new Proxy(Array.from({length}, (_, i) => i * 2), {
      get(array, key) {
        events.push(key);
        if (key === fault) throw marker;
        return Reflect.get(array, key);
      },
    });
    const collect = instance.collect;
    let result;
    try { result = await collect(values); }
    catch (error) { assert.equal(error, marker); result = 'rethrown'; }
    return {events, result, saved: instance.saved};
  }
  let comparisons = 0;
  for (const suspend of [false, true]) for (const rethrow of [false, true]) {
    const code = `class Base { constructor(seed) { this.seed = seed; } }
      export class Collector extends Base {
        constructor(seed, finish, report) {
          super(seed);
          this.finish = finish;
          this.report = report;
          this.collect = ${suspend ? 'async ' : ''}(input) => {
            const callbacks = [];
            try {
              for (let i = 0; i < input.length; ++i) {
                const value = input[i];
                callbacks.push(() => value + this.seed + i);
              }
              ${suspend ? 'await this.finish();' : ''}
              return callbacks.map(callback => callback());
            } catch (failure) { ${rethrow ? 'throw failure;' : 'return this.report(failure);'} }
          };
          this.saved = this.seed;
        }
      }`;
    const {Collector: original} = await import(`data:text/javascript,${encodeURIComponent(code)}`);
    const name = `renewed-frame-${suspend ? 'async' : 'sync'}-${rethrow ? 'rethrow' : 'catch'}`;
    for (const level of [0, 1, 2]) {
      const {row, output} = compile(name, level, code, 24);
      assert.ok(row.source_complete, `${name}/O${level} ${JSON.stringify(row.source_failure)}`);
      const {Collector: recovered} = await import(pathToFileURL(join(output, row.source)));
      for (const length of [0, 1, 4]) for (const fault of ['', 'length', '1', 'finish']) {
        assert.deepEqual(await observe(recovered, length, fault), await observe(original, length, fault),
          `${name}/O${level} length=${length} fault=${fault}`);
        ++comparisons;
      }
    }
  }
  return comparisons;
}

async function checkCleanupCaptures() {
  const variants = [
    ['sync-break', '', 'break'],
    ['async-break', 'async', 'break'],
    ['async-return', 'async', 'return this.value'],
  ];
  const observe = async (Derived, arrival, fault) => {
    const events = [];
    const marker = new Error('cleanup');
    const step = (event, value) => {
      events.push(event);
      if (event === fault) throw marker;
      return value;
    };
    const held = [];
    const receiver = new Derived(17, value => {
      step(`perform-${value}`);
      if (fault === 'reject') return Promise.reject(marker);
    }, read => {
      held.push(read);
      const value = read();
      return step(`probe-${value}`, arrival === value);
    });
    const items = {
      [Symbol.iterator]() {
        let index = 0;
        return step('iterator', {
          next() { return step('next', index === 2 ? {done: true} : {value: ++index}); },
          return() { return step('close', {done: true}); },
        });
      },
    };
    const resolve = receiver.resolve;
    try {
      const value = await resolve(items);
      return {events, value, saved: held.map(read => read()), done: receiver.done};
    } catch (error) {
      assert.equal(error, marker);
      return {events, error: true, saved: held.map(read => read()), done: receiver.done};
    }
  };
  let comparisons = 0;
  for (const [name, modifier, exit] of variants) {
    const code = `export class Derived extends Object {
      constructor(value, perform, probe) {
        super();
        this.value = value;
        this.resolve = ${modifier} items => {
          for (let entry of items) {
            const read = () => entry;
            if (probe(read)) ${exit};
            ${modifier ? 'await ' : ''}perform(read());
          }
          return this.value;
        };
        this.done = true;
      }
    }`;
    const {Derived: original} = await import(`data:text/javascript,${encodeURIComponent(code)}`);
    for (const api of [12, 18]) for (const level of [0, 1, 2]) {
      const label = `cleanup-${name}-api${api}`;
      const {row, output} = compile(label, level, code, api);
      assert.ok(row.source_complete, `${label}/O${level} ${JSON.stringify(row.source_failure)}`);
      const {Derived: recovered} = await import(pathToFileURL(join(output, row.source)));
      const faults = ['', 'iterator', 'next', 'probe-1', 'perform-1', 'close'];
      if (modifier) faults.push('reject');
      for (const arrival of [0, 1, 2]) for (const fault of faults) {
        assert.deepEqual(await observe(recovered, arrival, fault), await observe(original, arrival, fault),
          `${label}/O${level} arrival=${arrival} fault=${fault}`);
        ++comparisons;
      }
    }
  }
  return comparisons;
}

async function checkCapturedFieldInitialization() {
  const layouts = [
    ['created-after-super', 'super(target); visit(() => this);'],
    ['private-until-super', 'const read = () => this; super(target); visit(read);'],
    ['another-binding', 'visit(() => target); super(target);'],
    ['published-before-super', 'visit(() => this); super(target);'],
  ];
  function observe(Child, fault) {
    const events = [];
    const failure = {};
    const target = {};
    let capture;
    const receiver = new Proxy(target, {
      defineProperty(object, key, descriptor) {
        events.push(['field', key, capture ? capture() === receiver : null]);
        if (fault === 'field') throw failure;
        return Reflect.defineProperty(object, key, descriptor);
      },
    });
    let result;
    try {
      result = new Child(receiver, read => {
        capture = read;
        events.push(['publish', read() === receiver, target.field]);
        if (fault === 'publish') throw failure;
      }) === receiver;
    } catch (error) {
      assert.equal(error, failure);
      result = 'exact failure';
    }
    return {events, result, field: Object.getOwnPropertyDescriptor(target, 'field')};
  }
  let comparisons = 0;
  for (const [name, constructor] of layouts) {
    const code = `
      class Parent { constructor(target) { return target; } }
      export class Child extends Parent {
        field = 5;
        constructor(target, visit) { ${constructor} }
      }
    `;
    const {Child: original} = await import(`data:text/javascript,${encodeURIComponent(code)}`);
    for (const level of [0, 1, 2]) {
      const {row, output} = compile(name, level, code, 24);
      if (name === 'published-before-super') {
        assert.equal(row.source_status, 3, JSON.stringify(row));
        assert.ok(row.source_failure.causes.some(cause =>
          cause.domain.endsWith('InstanceInitializationError') && cause.value === 9));
        continue;
      }
      assert.ok(row.source_complete, `${name}-O${level} ${JSON.stringify(row.source_failure)}`);
      const {Child: recovered} = await import(pathToFileURL(join(output, row.source)));
      for (const fault of ['', 'field', 'publish']) {
        assert.deepEqual(observe(recovered, fault), observe(original, fault), `${name}-O${level} ${fault}`);
        ++comparisons;
      }
    }
  }
  return comparisons;
}

async function checkExplicitResults() {
  let comparisons = 0;
  const load = text => import('data:text/javascript,' + encodeURIComponent(text));
  for (const [name, body] of Object.entries({
    direct: 'return input;',
    literalUndefined: 'return undefined;',
    copiedUndefined: 'const result = undefined; return result;',
    caughtUndefined: 'try { return undefined; } catch (error) { throw error; }',
    abrupt: 'throw input;',
    uninitialized: 'return this.value;',
    member: 'return input.open();',
    copied: 'const saved = input.open(); return saved;',
    caught: 'try { return input.open(); } catch (error) { throw error; }',
    guarded: 'try { if (input.initialize) super(); return input.open(); } catch (error) { throw error; }',
    conditional: 'if (input.initialize) super(); return input.open();',
  })) {
    const code = `export class Base {}
      export class Derived extends Base { constructor(input) { ${body} } }`;
    const original = (await load(code)).Derived;
    for (const level of [0, 1, 2]) {
      const {row, output} = compile('result-' + name, level, code, 18);
      assert.equal(row.source_status, 0, JSON.stringify({name, level, failure: row.source_failure}));
      const restored = (await load(readFileSync(join(output, row.source), 'utf8'))).Derived;
      for (const initialize of [true, false]) {
        for (const value of [{}, () => {}, undefined, null, false, 0, 3n, 'text', Symbol(), new Error()]) {
          const observe = Type => {
            const events = [];
            const input = {
              initialize,
              open() {
                events.push(this === input);
                if (value instanceof Error) throw value;
                return value;
              },
            };
            try {
              const result = new Type(name === 'direct' ? value : input);
              return [events, result === value ? 'explicit' : result instanceof Type ? 'receiver' : 'other'];
            } catch (error) {
              return [events, error === input ? 'input' : error === value ? 'original throw' : error.name];
            }
          };
          assert.deepEqual(observe(restored), observe(original), name);
          ++comparisons;
        }
      }
    }
  }
  return comparisons;
}

async function checkBareReceiverReturns() {
  const layouts = {
    captured: ['const read = () => this.value; this.read = read; return;'],
    nested: ['const read = () => () => this.value; this.read = read(); return;'],
    explicit: ['const read = () => this.value; this.read = read;', 'return visit(this);'],
  };
  const observe = (Derived, fault) => {
    const events = [];
    const marker = {}, explicit = {};
    let retained;
    const event = (name, value) => {
      events.push(name);
      if (name === fault) throw marker;
      return value;
    };
    const receiver = {
      set read(fn) { retained = fn; event('publish'); },
      get value() { return event('read', 13); },
      set saved(error) { assert.equal(error, marker); event('catch'); },
    };
    const outcome = run => {
      try { return run(); }
      catch (error) { assert.equal(error, marker); return 'thrown'; }
    };
    const result = outcome(() => new Derived(receiver, current => {
      assert.equal(current, receiver);
      return event('explicit return', explicit);
    }));
    const captured = retained && outcome(retained);
    return {events, result: result === receiver ? 'receiver' : result === explicit ? 'explicit' : result, captured};
  };
  let comparisons = 0;
  for (const [name, [body, completion = '']] of Object.entries(layouts)) {
    const code = `export class Base { constructor(receiver) { return receiver; } }
      export class Derived extends Base {
        constructor(receiver, visit) {
          super(receiver);
          try { ${body} } catch (error) { this.saved = error; }
          ${completion}
        }
      }`;
    const load = text => import('data:text/javascript,' + encodeURIComponent(text));
    const {Derived: original} = await load(code);
    for (const level of [0, 1, 2]) {
      const label = `bare-receiver-${name}-O${level}`;
      const {row, output} = compile(`bare-receiver-${name}`, level, code, 24);
      assert.ok(row.source_complete, `${label} ${JSON.stringify(row.source_failure ?? row.source_printing)}`);
      const {Derived: recovered} = await load(readFileSync(join(output, row.source), 'utf8'));
      for (const fault of ['', 'publish', 'read', 'explicit return']) {
        assert.deepEqual(observe(recovered, fault), observe(original, fault), `${label} ${fault}`);
        ++comparisons;
      }
    }
  }
  return comparisons;
}

try {
  for (const [name, body] of [['read', 'this'], ['invoke', 'this.action()']]) {
    for (const route of ['plain', 'caught', 'argument', 'rebind']) {
      const argument = route === 'argument';
      const steps = `
        const result = publish(${argument ? 'undefined' : 'read'});
        if (result !== undefined) return result;
        super(target, ${argument ? '{read: () => ' + body + '}' : 'undefined'});
        ${route === 'rebind' ? 'super({});' : ''}
      `;
      const code = `class Parent {
        constructor(target, callbacks) {
          if (callbacks) target.publish(callbacks.read);
          return target;
        }
      }
      export class Derived extends Parent {
        constructor(publish, target) {
          ${argument ? '' : 'const read = () => ' + body + ';'}
          ${route === 'caught' ? 'try {' + steps + '} catch (error) { throw error; }' : steps}
        }
      }`;
      for (const level of [0, 1, 2]) {
        const {row, output} = compile('early-' + route + '-' + name, level, code, 18);
        assert.ok(row.source_complete, JSON.stringify(row.source_failure));
        const {Derived} = await import(pathToFileURL(join(output, row.source)));
        for (const early of [false, true]) {
          let captured;
          const target = {
            action() { return this; },
            publish(read) {
              captured = read;
              assert.throws(read, ReferenceError);
            },
          };
          const replacement = {};
          const construct = () => new Derived(read => {
            if (!argument) target.publish(read);
            return early ? replacement : undefined;
          }, target);
          if (route === 'rebind' && !early) assert.throws(construct, ReferenceError);
          else assert.equal(construct(), early ? replacement : target);
          if (early && argument) assert.equal(captured, undefined);
          else if (early) assert.throws(captured, ReferenceError);
          else assert.equal(captured(), target);
        }
      }
    }
  }

  console.log(`Explicit constructor results: ${await checkExplicitResults()} behavior comparisons passed`);
  console.log(`Derived bare returns: ${await checkBareReceiverReturns()} behavior comparisons passed`);
  console.log(`Captured field initialization: ${await checkCapturedFieldInitialization()} behavior comparisons passed`);
  console.log(`Selected literal receiver: ${await checkReceiverInSelectedLiteral()} behavior comparisons passed`);
  console.log(`Derived capture cleanup: ${await checkCleanupCaptures()} behavior comparisons passed`);
  console.log(`Derived renewed capture frames: ${await checkRenewedCaptureFrames()} behavior comparisons passed`);
  await checkSelectedReferences();
  let comparisons = 0;
  for (const [name, body, state] of [
    ['await', 'await schedule(); return this.value;'],
    ['nested', 'const load = async () => { await schedule(); return this.value; }; return await load();'],
    ['private', 'const result = this.value; await schedule(); return () => result;'],
    ['caught', 'try { await schedule(); } catch (error) { record.push(error === record[0]); } return this.value;'],
    ['writable', 'await schedule(); state = this.value; return state;', 'let state = 0;'],
    ['writable-in-handler', 'try { await schedule(); } catch (_) { state = this.value; } return state;', 'let state = 0;'],
    ['writable-in-descendant', 'await schedule(); return () => { state = this.value; return state; };', 'let state = 0;'],
    ['private-writer', 'let local = 0; await schedule(); return () => { local = this.value; return local; };'],
    ['guarded-reference', `try { await schedule(); } catch (error) { record.push(error === record[0]); }
      return record.push('value:' + value + this.details?.name + this.value);`],
  ]) {
    const code = source(body, state);
    const {Derived: original} = await import(`data:text/javascript,${encodeURIComponent(code)}`);
    for (const level of [0, 1, 2]) {
      const {row, output} = compile(name, level, code);
      assert.ok(row.source_complete, `${name}-O${level} ${JSON.stringify(row.source_failure)}`);
      const {Derived: recovered} = await import(pathToFileURL(join(output, row.source)));
      for (const value of [-1, 0, 7]) for (const reject of [false, true]) {
        assert.deepEqual(await observe(recovered, value, reject), await observe(original, value, reject),
          `${name}-O${level} value=${value} reject=${reject}`);
        comparisons++;
      }
    }
  }
  console.log(`Derived async captures: ${comparisons} behavior comparisons passed`);
  let referenceComparisons = 0;
  for (const [name, argument, caught, suspend = true] of [
    ['reference-direct', '{width: this.config.width, height: this.config.height, name: this.config.name}', false],
    ['reference-nested', '{options: {width: this.config.width, height: this.config.height}, name: this.config.name}', false],
    ['reference-siblings', '{options: {width: this.config.width}, name: this.config.name}, {height: this.config.height, extra: this.config.extra}', true],
    ['reference-normal-nullish', 'this.config.width, this.config.optional ?? this.config.height', false, false],
    ['reference-normal-conditional', 'this.config.width, this.config.optional != null ? this.config.height : this.config.extra', false, false],
  ]) {
    const code = referenceSource(argument, caught, suspend);
    const {Derived: original} = await import(`data:text/javascript,${encodeURIComponent(code)}`);
    for (const level of [0, 1, 2]) {
      const {row, output} = compile(name, level, code);
      assert.ok(row.source_complete, `${name}-O${level} ${JSON.stringify(row.source_failure)}`);
      const {Derived: recovered} = await import(pathToFileURL(join(output, row.source)));
      const faults = ['', 'scene', 'lookup', 'width', 'height', 'name', 'extra', 'invoke', 'result'];
      if (suspend) faults.push('reject');
      else faults.push('optional', 'retained', 'undefined');
      for (const fault of faults) {
        assert.deepEqual(await observeReference(recovered, fault), await observeReference(original, fault),
          `${name}-O${level} fault=${fault}`);
        referenceComparisons++;
      }
    }
  }
  console.log(`Derived member references: ${referenceComparisons} behavior comparisons passed`);
  let spreadComparisons = 0;
  for (const [name, callback] of [
    ['direct', '() => { this.values = [...this.values]; }'],
    ['nested', '() => () => { this.values = [...this.values]; }'],
    ['mixed', '() => { this.values = [this.head, ...[...this.values], ...this.values, this.tail]; }'],
    ['caught', '() => { try { this.values = [...this.values]; } catch (error) { return error; } }'],
    ['async', 'async () => { await this.ready(); this.values = [...this.values]; }'],
  ]) {
    const code = `export class Base { constructor(receiver) { return receiver; } }
      export class Derived extends Base {
        constructor(receiver, publish) { super(receiver); publish(${callback}); }
      }`;
    const {Derived: original} = await import(`data:text/javascript,${encodeURIComponent(code)}`);
    for (const api of [12, 18]) for (const level of [0, 1, 2]) {
      const variant = `spread-${name}-api${api}`;
      const {row, output} = compile(variant, level, code, api);
      assert.ok(row.source_complete, `${variant}-O${level} ${JSON.stringify(row.source_failure)}`);
      const {Derived: recovered} = await import(pathToFileURL(join(output, row.source)));
      for (const fault of ['', 'head', 'tail', 'ready', 'get', 'iterator', 'next', 'set']) {
        assert.deepEqual(await observeSpread(recovered, fault), await observeSpread(original, fault),
          `${variant}-O${level} fault=${fault}`);
        spreadComparisons++;
      }
    }
  }
  console.log(`Derived receiver array spreads: ${spreadComparisons} behavior comparisons passed`);
} finally {
  rmSync(directory, {recursive: true, force: true});
}
