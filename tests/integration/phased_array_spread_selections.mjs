// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import { execFileSync } from 'node:child_process';
import { copyFileSync, mkdtempSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { dirname, join } from 'node:path';
import { pathToFileURL } from 'node:url';

const [structure, compiler] = process.argv.slice(2);
const directory = mkdtempSync(join(process.cwd(), 'abcd-spread-selections-'));
const cases = {
  argument: 'receiver.send(input.first, input.second, ...[input.third, value ?? new Fallback()])',
  nested: '[input.first, ...[input.second, value ?? finish()]]',
  spreadBeforeSelection: '[input.first, ...[...items, value ?? finish()]]',
  selectionBeforeSpread: '[input.first, value ?? finish(), ...items]',
  selectedIterable: '[input.first, ...(value == null ? items : other)]',
  siblings: '[input.first, ...[value ?? finish(), ...items, value ?? finish(), value == null ? finish() : value]]',
  separateChildren: '[input.first, ...[value ?? finish()], ...[...other, value ?? finish()], ...items]',
};

async function observe(run, value, failure) {
  const events = [];
  const sentinel = Object.freeze({ failure });
  const payload = Object.freeze({ payload: true });
  const event = name => {
    events.push(name);
    if (failure === name) throw sentinel;
  };
  const input = {
    get first() { event('first'); return 1; },
    get second() { event('second'); return 2; },
    get third() { event('third'); return 3; },
  };
  function finish() { event('fallback'); return payload; }
  function Fallback() { event('construct'); return payload; }
  function iterable(name) {
    return {
      [Symbol.iterator]() {
        event(name);
        let done = false;
        return { next() {
          event('next');
          if (done) return { done };
          done = true;
          return { get done() { event('done'); return false; }, get value() { event('value'); return payload; } };
        } };
      },
    };
  }
  const receiver = {
    get send() {
      event('callee');
      return function (...args) {
        assert.equal(this, receiver);
        event('call');
        return args;
      };
    },
  };
  const result = await run(receiver, input, value, iterable('items'), iterable('other'), finish, Fallback);
  return {
    events,
    result: result === sentinel ? 'caught' : result.map(v => v === payload ? 'payload' : v),
  };
}

// Compare the saved value's identity and every original effect surrounding its
// read. A getter can replace both callees, or throw before the actual call.
async function observePhiCall(run, select, fault, prefix) {
  const events = [];
  const marker = {};
  const left = {}, right = {};
  const event = name => {
    events.push(name);
    if (fault === name) throw marker;
  };
  const out = {get consume() {
    event('out');
    return function (...items) {
      assert.equal(this, out);
      event('call');
      if (prefix) assert.equal(items.shift(), select ? 0 : 1);
      assert.equal(items[0], select ? left : right);
      return items[1];
    };
  }};
  const source = {get make() {
    event('source');
    return function (self, saved, last, tail) {
      assert.equal(this, source);
      assert.equal(self, source);
      assert.equal(tail, 7);
      event('make');
      return {[Symbol.iterator]() {
        event('iterator');
        let index = 0;
        const values = [saved, last];
        return {next() { event('next'); return { value: values[index], done: index++ === values.length }; }};
      }};
    };
  }};
  const box = {
    left() { event('left'); return left; },
    right() { event('right'); return right; },
    get last() {
      event('last');
      if (fault === 'replace') {
        Object.defineProperty(out, 'consume', { value() { events.push('wrong consume'); } });
        Object.defineProperty(source, 'make', { value() { events.push('wrong make'); } });
      }
      return 9;
    },
    end(saved) { assert.equal(saved, select ? left : right); event('finally'); },
  };
  try {
    const value = await run(out, source, box, select, 7);
    return {events, value: value === marker ? 'caught' : value};
  } catch (error) {
    if (error !== marker) throw error;
    return {events, value: 'thrown'};
  }
}

async function observeArrayCallSuffix(run, absent, fault, replace) {
  const events = [];
  const failure = Object.freeze({});
  const selected = Object.freeze({});
  const mark = (name, value) => {
    events.push(name);
    if (fault === name) throw failure;
    return value;
  };
  const receiver = {
    get first() { return mark('first', 4); },
    get last() { return mark('last', 8); },
    get send() {
      return mark('send lookup', function (...args) {
        assert.equal(this, receiver);
        assert.equal(args[1], selected);
        return mark('send', {
          [Symbol.iterator]() {
            mark('iterator');
            let index = 0;
            return {next() {
              const at = index++;
              mark('next');
              return { get done() { return mark('done', at >= args.length); },
                get value() { return mark('value', args[at]); } };
            }};
          },
        });
      });
    },
  };
  const input = {
    get item() { return mark('item', absent ? null : selected); },
    left() { assert.equal(this, input); return mark('left', selected); },
    right() { assert.equal(this, input); return mark('right', selected); },
  };
  const state = {
    key() { assert.equal(this, state); return mark('key', 'other'); },
    get other() {
      if (replace) Object.defineProperty(receiver, 'send', {
        value() { assert.fail('callee was evaluated again after the arguments'); },
      });
      return mark('other lookup', function (argument) {
        assert.equal(this, state);
        assert.equal(argument, input);
        return mark('other call', 7);
      });
    },
    fallback() { assert.equal(this, state); return mark('fallback', selected); },
  };
  const normalize = value => value === selected ? 'selected' : value;
  try {
    const result = await run(receiver, input, state, absent, () => mark('await', 1));
    if (result === failure) return {events, error: 'caught'};
    return {events, result: result.map(normalize)};
  } catch (error) {
    assert.equal(error, failure);
    return {events, error: 'propagated'};
  }
}

function observeArrayCallPrefix(run, select, fault, replace) {
  const events = [];
  const marker = Object.freeze({});
  const argument = Object.freeze({});
  const chosen = Object.freeze({});
  const effect = (name, result) => {
    events.push(name);
    if (name === fault) throw marker;
    return result;
  };
  const state = {
    get options() {
      effect('options');
      if (replace) Object.defineProperty(receiver, 'emit', {
        value() { return effect('replacement'); },
      });
      return { get code() { return effect('code', argument); } };
    },
    get status() { return effect('status', 7); },
    invoke(...values) { return effect('plain call', values); },
  };
  const receiver = {
    get emit() {
      effect('callee');
      return function (...values) {
        assert.equal(this, receiver);
        return effect('member call', values);
      };
    },
    left() { assert.equal(this, receiver); return effect('left', chosen); },
    right() { assert.equal(this, receiver); return effect('right', chosen); },
  };
  const key = () => ({
    [Symbol.toPrimitive]() { return effect('key conversion', 'code'); },
  });
  const start = {
    [Symbol.iterator]() { return effect('spread', [3][Symbol.iterator]()); },
  };
  const label = value => value === argument ? 'argument' : value === chosen ? 'chosen' : value;
  const result = run(receiver, state, start, select, key);
  return {
    events,
    result: result === marker ? 'caught' : result.map(value => Array.isArray(value) ? value.map(label) : label(value)),
  };
}

function exportRecord(source, name, level, api) {
  const label = `${name}-${api}-O${level}`;
  const abc = join(directory, `${label}.abc`);
  execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', `--target-api-version=${api}`,
    `--record-name=${name}`, `--opt-level=${level}`, `--output=${abc}`, source]);
  const output = join(directory, label);
  execFileSync(structure, [abc, output, '--debug-artifacts', '--workers', '8']);
  const records = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8')).records;
  const [record] = records.filter(record => record.source_status !== 2);
  return {record, label, output};
}

async function decompile(source, name, level, api = 12, dependency) {
  const {record, label, output} = exportRecord(source, name, level, api);
  assert.equal(record?.source_complete, true, `${label}: ${JSON.stringify(record?.source_failure)}`);
  const emitted = join(output, record.source);
  // Ark construct-spread output needs the pinned frontend. Run its JS
  // subset under Node as a separate observation of ordinary constructors.
  if (emitted.endsWith(".ets")) {
    const rebuilt = join(output, "rebuilt.abc");
    execFileSync(compiler, ["--module", "--merge-abc", "--extension=js", `--target-api-version=${api}`,
      `--opt-level=${level}`, `--output=${rebuilt}`, emitted]);
    return (await import("data:text/javascript;base64," + readFileSync(emitted).toString("base64"))).run;
  }
  if (dependency) copyFileSync(join(directory, dependency), join(dirname(emitted), dependency));
  return (await import(pathToFileURL(emitted))).run;
}

async function checkSpreadConstructionArms() {
  const left = 'binding.has(input.list) ? [...(opts.items ?? []), {id: input?.second, value: input?.item?.value}] : undefined';
  const right = 'binding.has(input.other) ? [...(opts.values ?? []), {id: input?.third, value: input?.other?.value}] : undefined';
  const variants = {
    spreadArmObject: `owner.send({a: input?.first, b: ${left}, c: ${right}, d: owner.title + binding.label});`,
    spreadArmArguments: `owner.send(input?.first, ${left}, ${right}, owner.title + binding.label);`,
    spreadArmExisting: `owner.send({a: input?.first, b: ${left.replace('...(opts.items ?? [])', 'opts.items ?? []')},
      c: ${right.replace('...(opts.values ?? [])', 'opts.values ?? []')}, d: owner.title + binding.label});`,
  };
  function observe(run, enabled, inputKind, replace, fault) {
    const events = [];
    const marker = {};
    const calls = [];
    const iterableNames = new Map();
    const log = (label, value) => {
      events.push(label);
      if (events.length === fault) throw marker;
      return value;
    };
    const iterable = name => {
      const value = { [Symbol.iterator]() {
        log(`iterator ${name}`);
        let step = 0;
        return {
          next() {
            const index = log(`next ${name}`, step++);
            return {get done() { return log(`done ${name}`, index > 0); },
              get value() { return log(`value ${name}`, name); }};
          },
          return() { return log(`close ${name}`, {}); },
        };
      }};
      iterableNames.set(value, name);
      return value;
    };
    function describe(value) {
      if (iterableNames.has(value)) return {iterable: iterableNames.get(value)};
      if (Array.isArray(value)) return value.map(describe);
      if (value && typeof value === 'object') {
        return Object.fromEntries(Object.entries(value).map(([key, item]) => [key, describe(item)]));
      }
      return value;
    }
    const owner = {
      get send() { return log('read method', function (...args) {
        assert.equal(this, owner);
        log('call');
        calls.push(describe(args));
      }); },
      get title() { return log('title', 'report'); },
    };
    const binding = {
      has(key) {
        assert.equal(this, binding);
        const bit = Number(key);
        return log(`test ${bit}`, Boolean(enabled & bit));
      },
      get label() { return log('label', ':'); },
      report(error) { return log(error === marker ? 'catch injected' : `catch ${error.name}`, 'caught'); },
    };
    const item = {get value() { return log('item value', 9); }};
    const other = {valueOf() { return log('other conversion', 2); }, get value() { return log('other value', 8); }};
    const input = {
      get first() { return log('first', 1); },
      get second() { return log('second', 2); },
      get third() { return log('third', 3); },
      get list() { return log('list', 1); },
      get item() { return log('item', inputKind === 'nullish' ? null : item); },
      get other() { return log('other', inputKind === 'nullish' ? 2 : other); },
    };
    const opts = {
      get items() {
        if (replace) Object.defineProperty(owner, 'send', {value() { assert.fail('method re-read'); }});
        return log('items', inputKind === 'nullish' ? null : inputKind === 'invalid' ? 4 : iterable('items'));
      },
      get values() { return log('values', inputKind === 'nullish' ? undefined : iterable('values')); },
    };
    try {
      return {events, calls, result: run(owner, input, opts, binding)};
    } catch (error) {
      if (error !== marker && !(error instanceof TypeError)) throw error;
      return {events, calls, error: error === marker ? 'injected' : error.name};
    }
  }
  const counts = {ordinary: 0, protected: 0};
  for (const [variant, body] of Object.entries(variants)) for (const scope of Object.keys(counts)) {
    const name = `${variant}-${scope}`;
    const code = scope === 'protected' ? `try { ${body} } catch (error) { return binding.report(error); }` : body;
    const source = join(directory, `${name}.mjs`);
    writeFileSync(source, `export function run(owner, input, opts, binding) { ${code} }`);
    const original = (await import(pathToFileURL(source))).run;
    for (const api of [18, 24]) for (const level of [0, 1, 2]) {
      const emitted = await decompile(source, name, level, api);
      for (const enabled of [0, 1, 2, 3]) for (const replace of [false, true]) {
        for (const kind of ['iterable', 'nullish', 'invalid']) {
          const normal = observe(original, enabled, kind, replace, 0);
          for (let fault = 0; fault <= normal.events.length; ++fault) {
            assert.deepEqual(observe(emitted, enabled, kind, replace, fault),
              observe(original, enabled, kind, replace, fault), `${name}-${api}-O${level}/${enabled}/${kind}/${replace}/${fault}`);
            ++counts[scope];
          }
        }
      }
    }
  }
  return counts;
}

function observeSavedSpread(run, first, second, fault) {
  const events = [];
  const calls = [];
  const sentinel = Object.freeze({ fault });
  const event = name => {
    events.push(name);
    if (fault === name) throw sentinel;
  };
  const iterable = name => ({
    [Symbol.iterator]() {
      event(`${name} iterator`);
      let next = 0;
      return { next() {
        event('next');
        return { done: next++ !== 0, get value() { event('value'); return name; } };
      } };
    },
  });
  const key = Object.freeze({});
  let iteration = 0;
  let replaced = false;
  const input = {
    keep() { event('keep'); return iteration++ < 2; },
    before() { event('before'); },
    key() { assert.equal(this, input); event('key'); return key; },
    get slot() { event('slot'); return key; },
    scan(value, other) {
      assert.equal(this, input);
      assert.equal(value, key);
      assert.equal(other, null);
      event('scan');
      replaced = true;
      return first === 'items' ? iterable('first') : first;
    },
    read(value, other) {
      assert.equal(this, input);
      assert.equal(value, key);
      assert.equal(other, null);
      event('read');
      return second === 'items' ? iterable('second') : second;
    },
    get observe() { event('observe'); },
    follow(value) { event('follow'); assert.ok(value == null || value[Symbol.iterator]); },
    fallback(...values) { event('fallback'); calls.push(values); return iterable('fallback'); },
    get sink() {
      const name = replaced ? 'replacement' : 'original';
      event(`get ${name}`);
      return function (...values) {
        assert.equal(this, input);
        event(`call ${name}`);
        calls.push(values);
      };
    },
  };
  try {
    run(input);
    return { events, calls };
  } catch (error) {
    if (error !== sentinel && !(error instanceof TypeError)) throw error;
    return { events, calls, error: error === sentinel ? 'sentinel' : error.name };
  }
}

async function observeOrdinary(run, absent, fault) {
  const events = [];
  const sentinel = Object.freeze({});
  const event = (name) => {
    events.push(name);
    if (fault === name) throw sentinel;
  };
  const items = {
    get convert() {
      event('get convert');
      return function (selected) {
        assert.equal(this, items);
        event('convert');
        return selected ?? [8];
      };
    },
    get map() {
      event('get map');
      return function (fn) {
        assert.equal(this, items);
        event('map');
        return [fn()];
      };
    },
    [Symbol.iterator]() {
      event('iterator');
      let next = 0;
      return { next() {
        event('next');
        return next++ ? { done: true } : { get value() { event('value'); return 7; } };
      } };
    },
  };
  const receiver = {
    get send() {
      event('callee');
      return function (...args) {
        assert.equal(this, receiver);
        event('call');
        return args;
      };
    },
  };
  const readState = () => {
    event('state');
    Object.defineProperty(receiver, 'send', { value() { event('replacement'); } });
  };
  const input = {
    get prefix() { event('prefix'); return 5; },
    get list() {
      event('list');
      readState();
      return absent === null ? items : absent === 'first' ? undefined : null;
    },
    get key() {
      event('key');
      return { [Symbol.toPrimitive]() { event('coerce key'); return 'send'; } };
    },
    get state() {
      readState();
      return absent === 'state' ? null : {
        get label() { event('label'); return 'selected base'; },
        get total() {
          event('total');
          return { [Symbol.toPrimitive]() { event('coerce total'); return 2; } };
        },
        get first() {
          event('first');
          return absent === 'first' ? undefined : {
            get second() { event('second'); return absent === 'second' ? null : items; },
            get label() { event('label'); return 'selected element'; },
            [Symbol.iterator]() { event('first iterator'); return items[Symbol.iterator](); },
          };
        },
      };
    },
  };
  try {
    const result = await run(receiver, input, absent === null, items, [8], () => {
      event('finish');
      return 9;
    });
    return { events, result };
  } catch (error) {
    return { events, error: error === sentinel ? 'sentinel' : error.name };
  }
}

function observeFields(run, value, fault) {
  const events = [];
  const calls = [];
  const sentinel = Object.freeze({ fault });
  let retained;
  const event = name => {
    events.push(name);
    if (fault === name) throw sentinel;
  };
  const invoke = name => function (argument) {
    assert.equal(this, receiver);
    event(name);
    calls.push({ argument, sameArray: retained === undefined || retained === argument.expanded });
    return name;
  };
  const receiver = {
    get send() {
      event('member');
      return invoke('original');
    },
  };
  const input = {
    get first() { event('first'); return 4; },
    observe(array) { event('observe'); retained = array; array.push(5); },
  };
  const iterable = name => ({
    [Symbol.iterator]() {
      event(`${name} acquire`);
      let next = 0;
      return {
        next() {
          event(`${name} next`);
          const index = next++;
          return {
            get done() { event(`${name} done`); return index === 2; },
            get value() { event(`${name} value`); return index + 1; },
          };
        },
        return() { event(`${name} close`); return { done: true }; },
      };
    },
  });
  const result = run(receiver, input, value, iterable('items'), iterable('keys'), () => {
    event('fallback');
    Object.defineProperty(receiver, 'send', { value: invoke('replacement') });
    return 7;
  });
  return { events, calls, result: result === sentinel ? 'caught' : result };
}


function observeNestedObject(run, absent, fault, replaceCallee = false) {
  const token = Object.freeze({ fault });
  const events = [];
  const event = name => {
    events.push(name);
    if (name === fault) throw token;
  };
  const state = {
    get() {
      assert.equal(this, state);
      event('get');
      return { [Symbol.toPrimitive](hint) {
        assert.equal(hint, 'default');
        event('convert');
        return 'title';
      } };
    },
  };
  const nested = {
    get() { assert.equal(this, nested); event('nested get'); return 29; },
  };
  let shared;
  const send = name => function (...args) {
    assert.equal(this, host);
    event(`call ${name}`);
    return args;
  };
  const host = {
    get send() { event('get original'); return send('original'); },
    one() { assert.equal(this, host); event('one'); return 31; },
    first() { assert.equal(this, host); event('first'); return 13; },
    get n() { event('n'); return 17; },
    get state() { event('state'); return absent ? null : state; },
    get nested() { event('nested state'); return absent === 'both' ? null : nested; },
    handle(error) { event('catch'); assert.equal(error, token); return 'caught'; },
    observe(object) { event('observe'); shared = object; object.extra = 19; },
    observeSelection() { event('observe selection'); },
    observeArgument(args) { event('observe argument'); args.push('observed'); },
  };
  const iterable = name => ({
    [Symbol.iterator]() {
      event(`${name} iterator`);
      if (name === 'first' && replaceCallee) {
        Object.defineProperty(host, 'send', {
          get() { event('get replacement'); return send('replacement'); },
        });
      }
      let index = 0;
      return { next() {
        event(`${name} next`);
        const current = index++;
        return {
          get done() { event(`${name} done`); return current === 2; },
          get value() { event(`${name} value`); return current; },
        };
      } };
    },
  });
  function Entry(x) { event('Entry'); this.x = x; }
  function Group(meta, fields) {
    event('Group');
    assert.notEqual(fields[0].x, fields[1].x);
    assert.notEqual(fields[0].x.badge.params, fields[1].x.badge.params);
    this.meta = meta;
    this.fields = fields;
  }
  const describe = value => value === null || typeof value !== 'object' ? value : {
    type: Object.getPrototypeOf(value)?.constructor?.name,
    properties: Object.keys(value).map(key => [key, describe(value[key])]),
  };
  try {
    const value = run(iterable('first'), iterable('tail'), host, Entry, Group);
    if (shared) assert.ok(value.at(-1) === shared && value.at(-2) === shared);
    return { events, value: describe(value) };
  } catch (error) {
    if (error !== token) throw error;
    return { events, value: 'thrown' };
  }
}

async function checkArrayPredicateContinuations() {
  const predicate = 'items === input.state?.first?.second';
  const selected = 'input.state?.first?.second?.map(finish)';
  const fallback = 'input.state?.first?.label';
  const siblings = 'input.state?.total + input.state?.first?.label';
  const predicateCases = {
    // Reading state replaces send. The call still uses the earlier member.
    keptSpread: 'return receiver.send(...(input.state?.first ?? []));',
    keptComputed: 'return receiver[input.key](input.prefix, ...(input.state?.first ?? []));',
    // Here the replacement must run and the later observation needs the same value.
    observedKeep: 'const first = input.state?.first; return [receiver.send(...(first ?? [])), first === undefined];',
    selectedPredicateElement: `return [...items, ${predicate} ? ${selected} : ${fallback}];`,
    selectedPredicateSpread: `return [...items, ...(${predicate} ? ${selected} : other)];`,
    // The edge can own the finished array. A following effect instead
    // keeps the spread at its original statement, even when it throws.
    joinedSpreads: `let result = other;
      if (value) result = [...(input.list ?? []), ...(input.list ?? [])];
      return result;`,
    joinedFallback: `let result = other;
      if (!value) result = [...items, ...(input.list ?? other)];
      return result;`,
    spreadBeforeEffect: `let result = other;
      if (value) { result = [...items, ...(input.list ?? [])]; finish(); }
      return result;`,
    savedPredicateBeforeSpread: `const matches = ${predicate}; return [...items, matches ? ${selected} : ${fallback}];`,
    selectedPredicateWithoutSpread: `return [${predicate} ? ${selected} : ${fallback}];`,
    selectedSiblingsAfterSpread: `return [...items, ${siblings}, finish()];`,
    selectedSiblingsInCall: `return receiver.send(...items, ${siblings}, finish());`,
  };
  let predicateComparisons = 0;
  for (const [name, body] of Object.entries(predicateCases)) {
    const source = join(directory, `${name}.mjs`);
    writeFileSync(source, `export function run(receiver, input, value, items, other, finish) { ${body} }`);
    const original = (await import(pathToFileURL(source))).run;
    if (name === 'selectedSiblingsAfterSpread') {
      // Saving the sum before the spread would move both reads and coercion.
      const moved = (receiver, input, value, items, other, finish) => {
        const sum = input.state?.total + input.state?.first?.label;
        return [...items, sum, finish()];
      };
      assert.notDeepEqual(await observeOrdinary(moved, null, null), await observeOrdinary(original, null, null));
    }
    for (const api of [12, 18, 24]) for (const level of [0, 1, 2]) {
      const emitted = await decompile(source, name, level, api);
      for (const absent of [null, 'state', 'first', 'second']) {
        for (const fault of [null, 'callee', 'call', 'replacement', 'prefix', 'key', 'coerce key',
          'iterator', 'next', 'value', 'list', 'state', 'first', 'second',
          'label', 'get map', 'map', 'finish', 'total', 'coerce total']) {
          assert.deepEqual(await observeOrdinary(emitted, absent, fault),
            await observeOrdinary(original, absent, fault), `${name}-${api}-O${level}: ${absent} / ${fault}`);
          ++predicateComparisons;
        }
      }
    }
  }
  console.log(`Array predicate selections: ${predicateComparisons} behavior comparisons passed`);
}

function observeLiteralReference(run, value, fault) {
  const events = [];
  const sentinel = {};
  const event = name => {
    events.push(name);
    if (name === fault) throw sentinel;
  };
  const outer = {get send() {
    event('outer lookup');
    return function (...values) {
      assert.equal(this, outer);
      event('outer call');
      return values;
    };
  }};
  const inner = {get read() {
    event('inner lookup');
    if (fault === 'noncallable') return 42;
    return function (first, second, selected) {
      assert.equal(this, inner);
      event('inner call');
      events.push([first, second, selected]);
      return {
        selected,
        [Symbol.iterator]() {
          event('iterator');
          let pending = true;
          return {next() {
            event('next');
            if (!pending) return {done: true};
            pending = false;
            return {done: false, value: selected};
          }};
        },
      };
    };
  }};
  const input = {get first() {
    event('first');
    Object.defineProperty(outer, 'send', {value() { event('wrong outer call'); }});
    Object.defineProperty(inner, 'read', {value() { event('wrong inner call'); }});
    return 1;
  }, get second() { event('second'); return 2; }};
  const result = run(outer, inner, input, value, error => {
    events.push(['catch', error === sentinel, error instanceof TypeError]);
    return [];
  });
  const describe = result => Array.isArray(result) ? result.map(describe) :
    typeof result === 'object' && result ? result.selected : result;
  return {events, result: describe(result)};
}

async function testLiteralReferences() {
  const call = 'inner.read(input.first, input.second, value ?? false)';
  const examples = {
    selectedSpreadArgument: `outer.send(...${call})`,
    conditionalSpreadArgument: `outer.send(...${call.replace('value ?? false', 'value ? "yes" : "no"')})`,
    selectedArrayElement: `[${call}]`,
    selectedNestedArray: `outer.send([${call}])`,
  };
  for (const [name, expression] of Object.entries(examples)) {
    const source = join(directory, `${name}.mjs`);
    writeFileSync(source, `export function run(outer, inner, input, value, report) {
      try { return ${expression}; } catch (error) { return report(error); }
    }`);
    const original = (await import(pathToFileURL(source))).run;
    for (const level of [0, 1, 2]) {
      const emitted = await decompile(source, name, level, 18);
      for (const value of [null, undefined, false, 'present']) {
        for (const fault of [null, 'outer lookup', 'inner lookup', 'first', 'second',
          'inner call', 'iterator', 'next', 'outer call', 'noncallable']) {
          assert.deepEqual(observeLiteralReference(emitted, value, fault),
            observeLiteralReference(original, value, fault), `${name}-O${level}: ${value} / ${fault}`);
        }
      }
    }
  }
  console.log('Literal member arguments: 320 behavior comparisons passed');
}

async function checkBufferedMemberSpread() {
  const variants = {
    getter: 'host.send(2, host.n, ...(items ?? []))',
    arithmetic: 'host.send(2, host.n - 2, ...(items ?? []))',
    twoSpreads: 'host.send(2, host.one(), ...(items ?? []), ...tail)',
    suffix: 'host.send(2, host.one(), ...(items ?? []), host.n)',
    unbuffered: 'host.send(host.one(), host.n, ...(items ?? []))',
  };
  const faults = [null, 'get original', 'get replacement', 'one', 'n',
    'first iterator', 'first next', 'first done', 'first value',
    'tail iterator', 'tail next', 'tail done', 'tail value', 'call original', 'call replacement'];
  let comparisons = 0;
  for (const [name, expression] of Object.entries(variants)) {
    const label = `buffered-member-${name}`;
    const source = join(directory, `${label}.mjs`);
    writeFileSync(source, `export function run(items, tail, host) { return ${expression}; }`);
    const original = (await import(pathToFileURL(source))).run;
    for (const api of [17, 24]) for (const level of [0, 1, 2]) {
      const emitted = await decompile(source, label, level, api);
      for (const mode of ['iterable', 'undefined', 'null']) {
        const supply = run => (items, tail, host) =>
          run(mode === 'iterable' ? items : mode === 'null' ? null : undefined, tail, host);
        for (const replace of [false, true]) for (const fault of faults) {
          assert.deepEqual(observeNestedObject(supply(emitted), false, fault, replace),
            observeNestedObject(supply(original), false, fault, replace),
            `${label}-${api}-O${level}/${mode}/${replace}/${fault}`);
          ++comparisons;
        }
      }
    }
  }
  console.log(`Buffered member spreads: ${comparisons} behavior comparisons passed`);
}

async function checkDecisionCursors() {
  const variants = {
    unionSize: ['gate || new Set([...left, ...right]).size > input.length', true],
    guardedSize: ['gate && new Set([...left, ...right]).size > input.length', false],
    resultLength: ['gate || [...left, ...right].length > input.length', true],
    spacedSpreads: ['gate || input.test([...left, input.value, ...right, input.last])', true],
    threeSpreads: ['gate || input.test([...left, ...right, ...input.last])', true],
  };
  const faults = [null, ...['left', 'right', 'last'].flatMap(name =>
    ['iterator', 'next', 'done', 'value'].map(step => `${name} ${step}`)),
    'length', 'value', 'last', 'test getter', 'test call'];
  async function observeDecision(run, gate, threshold, fault) {
    const events = [];
    const marker = {};
    function event(name) {
      events.push(name);
      if (name === fault) throw marker;
    }
    const spread = (name, values) => ({
      [Symbol.iterator]() {
        event(`${name} iterator`);
        let index = 0;
        return { next() {
          event(`${name} next`);
          const current = index++;
          return {
            get done() { event(`${name} done`); return current === values.length; },
            get value() { event(`${name} value`); return values[current]; },
          };
        } };
      },
    });
    const input = {
      get length() { event('length'); return threshold; },
      get value() { event('value'); return 4; },
      get last() { event('last'); return spread('last', [5, 6]); },
      get test() {
        event('test getter');
        return function (values) {
          assert.equal(this, input);
          const ordered = Array.from(values, value => typeof value === 'number' ? value : 'last');
          event('test call');
          events.push(ordered);
          return values.length > threshold;
        };
      },
    };
    const result = await run(gate, spread('left', [1, 2]), spread('right', [2, 3]), input);
    return { events, result: result === marker ? 'caught' : result };
  }
  let comparisons = 0;
  for (const [name, [condition, shortCircuit]] of Object.entries(variants)) {
    const source = join(directory, `${name}.mjs`);
    writeFileSync(source, `export async function run(gate, left, right, input) {
      try { if (${condition}) return 1; return 0; } catch (error) { return error; }
    }`);
    const original = (await import(pathToFileURL(source))).run;
    for (const level of [0, 1, 2]) {
      const emitted = await decompile(source, name, level, 18);
      for (const gate of [false, true]) for (const threshold of [0, 3, 4]) for (const fault of faults) {
        const expected = await observeDecision(original, gate, threshold, fault);
        if (gate === shortCircuit) assert.deepEqual(expected.events, []);
        assert.deepEqual(await observeDecision(emitted, gate, threshold, fault), expected,
          `${name}-O${level}/${gate}/${threshold}/${fault}`);
        ++comparisons;
      }
    }
  }
  console.log(`Array decision cursors: ${comparisons} behavior comparisons passed`);
}

async function checkCapturedSpread() {
  const bodies = {
    capturedIndex: 'const copy = [...items]; return copy[i];',
    capturedSuffix: 'return [...items, i];',
    capturedLength: 'const copy = [...items]; return copy.length + i;',
    capturedGetter: 'return [items.size, ...items, i];',
    capturedHandler: 'try { const copy = [...items]; return copy[i]; } catch (error) { return error; }',
  };
  function observe(run, fault) {
    const events = [];
    const items = {
      get size() { events.push('size'); return 9; },
      *[Symbol.iterator]() {
        events.push('iterate');
        if (fault) throw fault;
        yield* ['x', 'y', 'z'];
      },
    };
    const tasks = run(items);
    const results = [2, 0, 1, 2].map(i => {
      try { return ['return', tasks[i]()]; }
      catch (error) { return ['throw', error]; }
    });
    return {events, results};
  }
  for (const [name, body] of Object.entries(bodies)) {
    const source = join(directory, name + '.mjs');
    writeFileSync(source, `export function run(items) {
      const tasks = [];
      for (let i = 0; i < 3; ++i) tasks.push(() => { ${body} });
      return tasks;
    }`);
    const original = (await import(pathToFileURL(source))).run;
    for (const api of [12, 18]) for (const level of [0, 1, 2]) {
      const emitted = await decompile(source, name, level, api);
      for (const fault of [null, Symbol('iterator')]) {
        assert.deepEqual(observe(emitted, fault), observe(original, fault), `${name}-${api}-O${level}`);
      }
    }
  }
}

async function checkForwardedArrayCatch() {
  async function observe(run, select, before, after) {
    const events = [];
    const seed = Symbol.for('seed');
    const prepared = Symbol.for('prepared');
    const alternate = Symbol.for('alternate');
    const early = Symbol.for('early failure');
    const late = Symbol.for('late failure');
    const effect = (name, failure) => {
      events.push(name);
      if (failure === name) throw failure === before ? early : late;
    };
    const receiver = {
      prepare() { assert.equal(this, receiver); effect('prepare', before); return prepared; },
      get other() { effect('other', before); return alternate; },
      items() {
        assert.equal(this, receiver);
        effect('items', after);
        return {
          *[Symbol.iterator]() { effect('iterator', after); yield prepared; },
        };
      },
      tail() { assert.equal(this, receiver); effect('tail', after); return alternate; },
      report(error, saved, last) {
        assert.equal(this, receiver);
        events.push('report');
        return [error, saved, last];
      },
    };
    const result = await run(receiver, seed, async () => {
      await Promise.resolve();
      effect('await', before);
    }, select);
    return { events, result };
  }
  const cases = [
    ['forwardedArrayCatch', 'prior = receiver.prepare();'],
    ['forwardedArrayBranchCatch', 'if (select) prior = receiver.prepare(); else prior = receiver.other;'],
  ];
  for (const [name, prepare] of cases) {
    const source = join(directory, `${name}.mjs`);
    writeFileSync(source, `export async function run(receiver, seed, step, select) {
      let prior = seed, saved;
      try {
        ${prepare}
        await step();
      } catch (last) {
        try {
          return [...(select ? (saved = prior, receiver.items()) : (saved = prior, [])), receiver.tail()];
        } catch (error) {
          return receiver.report(error, saved, last);
        }
      }
      return prior;
    }`);
    const original = (await import(pathToFileURL(source))).run;
    for (const level of [0, 1, 2]) {
      const emitted = await decompile(source, name, level, 24);
      for (const select of [false, true]) for (const before of [null, 'prepare', 'other', 'await']) {
        for (const after of [null, 'items', 'iterator', 'tail']) {
          assert.deepEqual(await observe(emitted, select, before, after), await observe(original, select, before, after),
            `${name}-O${level}: ${select} / ${before} / ${after}`);
        }
      }
    }
  }
}

async function checkLoopConstructSpread() {
  function observe(run, fault) {
    const trace = [];
    const marker = {};
    const note = event => {
      trace.push(event);
      if (trace.length === fault) throw marker;
    };
    let version = 0;
    const hooks = {
      get ctor() {
        note('get');
        const saved = version;
        return function (...args) {
          note('new');
          assert.ok(new.target);
          return [saved, ...args];
        };
      },
      read(index) {
        note('read');
        ++version;
        if (!index) return null;
        return { *[Symbol.iterator]() { note('iterate'); yield index; } };
      },
      keep(array) { note('keep'); array.push(42); },
    };
    try { return [trace, run(hooks, [0, 1, 2])]; }
    catch (error) { assert.equal(error, marker); return [trace, 'throw']; }
  }
  for (const [name, body] of Object.entries({
    direct: 'out[i] = new hooks.ctor(...(hooks.read(k) ?? []));',
    guarded: 'if (k !== 1) { const j = k; out[i] = new hooks.ctor(...(hooks.read(j) ?? [])); }',
    retained: 'const args = [...(hooks.read(k) ?? [])]; hooks.keep(args); out[i] = new hooks.ctor(...args);',
  })) {
    const source = join(directory, name + 'Loop.mjs');
    writeFileSync(source, `export function run(hooks, keys) {
      const out = [];
      for (let i = 0; i < keys.length; ++i) { const k = keys[i]; ${body} }
      return out;
    }`);
    const original = (await import(pathToFileURL(source))).run;
    const steps = observe(original, 0)[0].length;
    for (const level of [0, 1, 2]) {
      const emitted = await decompile(source, name + 'Loop', level, 18);
      for (let fault = 0; fault <= steps; ++fault)
        assert.deepEqual(observe(emitted, fault), observe(original, fault), `${name}/${level}/${fault}`);
    }
  }
}

// The outer getter must run before the spreads. Each inner getter supplies
// one receiver, including when an earlier call replaces the outer method.
function observeSavedCall(run, enabled, fault) {
  const trace = [];
  function event(name) {
    trace.push(name);
    if (name === fault) throw new RangeError(name);
  }
  const client = {
    get send() {
      event('lookup');
      return function (key, options) {
        event(this === client ? 'send' : 'wrong receiver');
        return [key, options];
      };
    }
  };
  function group(name) {
    const owner = {
      get map() {
        event(name);
        Object.defineProperty(client, 'send', {value: () => event('replacement'), configurable: true});
        return function (f) {
          event(this === owner ? name + ' call' : 'wrong owner');
          return [f(name)];
        };
      }
    };
    return owner;
  }
  const root = {get client() { event('client'); return client; }};
  const input = {
    flag: enabled,
    get x() { event('x'); return fault === 'missing' ? null : {y: group('first')}; },
    get y() { event('y'); return group('second'); }
  };
  try {
    return [trace, run(root, input, value => value.toUpperCase())];
  } catch (error) {
    return [trace, error.name];
  }
}

async function checkSavedCalls() {
  for (const extra of [false, true]) {
    const name = extra ? 'withField' : 'direct';
    const source = join(directory, name + '.mjs');
    writeFileSync(source, `export function run(root, input, f) {
      return root.client.send(1, {
        ${extra ? 'prior: input.x != null,' : ''}
        items: input.flag ? [...input.x?.y?.map(f), ...input.y.map(f)] : []
      });
    }`);
    const original = (await import(pathToFileURL(source))).run;
    for (const level of [0, 1, 2]) {
      const {record, label, output} = exportRecord(source, name, level, 18);
      assert.ok(record?.source_complete || record?.approximate_source, label);
      const emitted = join(output, record.source ?? record.approximate_source);
      const recovered = (await import(pathToFileURL(emitted))).run;
      for (const enabled of [false, true]) {
        for (const fault of [null, 'client', 'lookup', 'x', 'missing', 'first', 'first call',
                             'y', 'second', 'second call', 'send']) {
          assert.deepEqual(observeSavedCall(recovered, enabled, fault),
            observeSavedCall(original, enabled, fault), `${label} ${enabled} ${fault}`);
        }
      }
    }
  }
}

try {
  await checkSavedCalls();
  // A retained producer and the array operand can observe distinct catch
  // states even when no other throwing operation separates them.
  for (const guarded of [false, true]) for (const after of [false, true]) {
    const name = 'awaitSpread' + Number(guarded) + Number(after);
    const source = join(directory, name + '.mjs');
    writeFileSync(source, `export async function run(h) {
      let step = 0;
      try {
        ${guarded ? 'if (!h.ready) {' : ''}
        const arg = h.source();
        step = 1;
        const result = await h.fetch(arg);
        ${after ? 'step = 2;' : ''}
        h.values = [...(result ?? [])];
        ${guarded ? '} else { h.values = []; }' : ''}
        h.ready = true;
      } catch (error) { h.report(step, error); }
    }`);
    const expected = (await import(pathToFileURL(source))).run;
    const observe = async (run, mode) => {
      const events = [], fault = {};
      const visit = key => { events.push(key); if (key === mode) throw fault; };
      const h = {
        ready: mode === 'skip',
        source() { visit('source'); return 7; },
        fetch(n) {
          visit('fetch'); events.push(n);
          if (mode === 'reject') return Promise.reject(fault);
          if (mode === 'empty') return null;
          return { *[Symbol.iterator]() { visit('spread'); yield n; } };
        },
        set values(items) { visit('store'); events.push(items); },
        report(step, error) { events.push([step, error === fault]); },
      };
      await run(h);
      return [events, h.ready];
    };
    for (const level of [0, 1, 2]) {
      const actual = await decompile(source, name, level, 18);
      for (const mode of ['source', 'fetch', 'reject', 'empty', 'spread', 'store', 'skip', 'normal'])
        assert.deepEqual(await observe(actual, mode), await observe(expected, mode), name + mode);
    }
  }

  await checkLoopConstructSpread();
  console.log(`spread construction arm behavior comparisons ${JSON.stringify(await checkSpreadConstructionArms())}`);
  const firstSelection = '(v = p.scan(p.key(), null)) === null || (p.observe, v === undefined) ? p.read(p.slot, null) : v';
  const testSaved = 'w !== null && (p.observe, w !== undefined)';
  const firstTest = testSaved.replace('w !== null', `(w = (${firstSelection})) !== null`);
  const savedSpreads = {
    savedKeepEdge: `p.sink(...(${firstTest} ? w : p.fallback()));`,
    savedFirstUse: `p.sink(...(${firstTest} ? w : p.fallback(w)));`,
    savedOutside: `w = (${firstSelection}); p.follow(w); p.sink(...(${testSaved} ? w : p.fallback()));`,
  };
  for (const [name, body] of Object.entries(savedSpreads)) {
    const source = join(directory, `${name}.mjs`);
    writeFileSync(source, `export function run(p) { let v, w; while (p.keep()) { p.before(); ${body} } }`);
    const original = (await import(pathToFileURL(source))).run;
    for (const level of [0, 1, 2]) {
      const emitted = await decompile(source, name, level, 24);
      const faults = [null, 'keep', 'before', 'get original', 'get replacement', 'key', 'scan',
        'observe', 'slot', 'read', 'follow', 'fallback', 'first iterator', 'second iterator',
        'fallback iterator', 'next', 'value', 'call original', 'call replacement'];
      for (const first of [null, undefined, 'items']) for (const second of [null, undefined, 'items']) {
        for (const fault of faults) {
          assert.deepEqual(observeSavedSpread(emitted, first, second, fault),
            observeSavedSpread(original, first, second, fault), `${name}-O${level}: ${first} / ${second} / ${fault}`);
        }
      }
    }
  }
  await checkCapturedSpread();
  await checkDecisionCursors();
  await testLiteralReferences();
  await checkArrayPredicateContinuations();
  await checkForwardedArrayCatch();
  await checkBufferedMemberSpread();
  const lateSpreads = {
    twoOptionalSpreads: '[...input.state?.first, ...input.state?.first?.second]',
    multipleLateSpreads: '[...items, ...input.state?.first?.second, ...(input.list ?? other), ...input.state?.first]',
    optionalAfterSpread: '[...items, ...input.state?.first?.second]',
    conditionalAfterSpread: '[...items, ...(value ? input.list : other)]',
    nullishAfterSpread: '[...items, ...(input.list ?? other)]',
    logicalAfterSpread: '[...items, ...(input.list || other)]',
    selectedElementBetweenSpreads: '[...items, input.state?.first?.label, ...(input.list ?? other), input.prefix]',
    optionalBeforeConversion: '[...items, input.state?.label + "!", ...other]',
    conditionalBeforeConversion: '[...items, (value ? input.prefix : finish()) + "!"]',
  };
  const ordinary = {
    optionalChain: 'receiver.send(...input.state?.first?.second?.map(finish))',
    computedMember: 'receiver[input.key](...input.state?.first?.second)',
    arrayArgument: 'receiver.send([...input.state?.first?.second])',
    trailingValue: 'receiver.send(...input.state?.first?.second, finish())',
    trailingSpread: 'receiver.send(...input.state?.first?.second, ...other)',
    ternary: 'receiver.send(...(value ? items : other))',
    lateElement: '[input.prefix, ...(input.state?.first?.second ?? other)]',
    lateBuffered: '[0, ...(value ? items : other)]',
    lateElements: '[input.prefix, 0, ...(value ? items : other), finish()]',
    lateMapped: '[input.prefix, 0, ...(value ? items : other).map(finish), ...items]',
    lateMember: 'receiver.send(input.prefix, ...(input.list ?? other))',
    lateMappedMember: 'receiver.send(input.prefix, 0, ...(input.list ?? other).map(finish))',
    lateOptionalMember: 'receiver.send(input.prefix, ...input.state?.first?.second)',
    lateComputedMappedMember: 'receiver[input.key](input.prefix, 0, ...(input.list ?? other).map(finish), ...items)',
  };
  const lateConversions = {
    lateConvert: 'receiver.send(...items.convert(input.state?.first?.second ?? other))',
    lateConvertPrefix: 'receiver.send(input.prefix, ...items.convert(input.state?.first?.second ?? other))',
    lateConvertArray: '[...items.convert(input.state?.first?.second ?? other)]',
  };
  for (const [name, expression] of Object.entries({...ordinary, ...lateConversions, ...lateSpreads})) {
    const source = join(directory, `${name}.mjs`);
    writeFileSync(source, `export function run(receiver, input, value, items, other, finish) {
      return ${expression};
    }`);
    const original = (await import(pathToFileURL(source))).run;
    const conversions = Object.hasOwn(lateConversions, name);
    const apis = conversions || Object.hasOwn(lateSpreads, name) ? [12, 18] : [12];
    for (const api of apis) for (const level of [0, 1, 2]) {
      const emitted = await decompile(source, name, level, api);
      const faults = [null, 'callee', 'prefix', 'key', 'coerce key', 'state', 'first',
        'second', 'label', 'list', 'first iterator', 'get map', 'map', 'iterator', 'next', 'value', 'finish', 'call'];
      if (conversions) faults.push('get convert', 'convert');
      for (const absent of [null, 'state', 'first', 'second']) {
        for (const fault of faults) {
          assert.deepEqual(await observeOrdinary(emitted, absent, fault),
            await observeOrdinary(original, absent, fault), `${name}-${api}-O${level}: ${absent} / ${fault}`);
        }
      }
    }
  }
  for (const [name, expression] of Object.entries(cases)) {
    const source = join(directory, `${name}.mjs`);
    writeFileSync(source, `export async function run(receiver, input, value, items, other, finish, Fallback) {
      try { return ${expression}; } catch (error) { return error; }
    }`);
    const original = (await import(pathToFileURL(source))).run;
    for (const level of [0, 1, 2]) {
      const emitted = await decompile(source, name, level);
      for (const value of [null, undefined, false, 0, '', 19]) {
        for (const failure of [null, 'callee', 'first', 'second', 'third', 'fallback', 'construct',
          'items', 'other', 'next', 'done', 'value', 'call']) {
          assert.deepEqual(await observe(emitted, value, failure), await observe(original, value, failure),
            `${name} O${level}: ${String(value)} / ${failure}`);
        }
      }
    }
  }
  const fields = 'head: input.first, selected: value === undefined ? fallback() : value, expanded: [...items], other: 0';
  const fieldCases = {
    throwing: `try { return receiver.send({${fields}}); } catch (error) { return error; }`,
    looped: `try { for (const key of keys) { receiver.send({${fields}, key}); } } catch (error) { return error; }`,
    early: 'try { return receiver.send({expanded: [0, ...items], selected: value ?? fallback(), tail: input.first}); } catch (error) { return error; }',
    split: `try { const payload = {${fields}}; return receiver.send(payload); } catch (error) { return error; }`,
    retained: 'try { const expanded = [...items]; input.observe(expanded); return receiver.send({head: input.first, selected: value ?? fallback(), expanded}); } catch (error) { return error; }',
    twoFields: 'try { return receiver.send({first: [0, ...items], selected: value ?? fallback(), last: [...keys]}); } catch (error) { return error; }',
  };
  for (const [name, body] of Object.entries(fieldCases)) {
    const source = join(directory, `${name}.mjs`);
    writeFileSync(source, `export function run(receiver, input, value, items, keys, fallback) { ${body} }`);
    const original = (await import(pathToFileURL(source))).run;
    for (const api of [17, 24]) for (const level of [0, 1, 2]) {
      const emitted = await decompile(source, name, level, api);
      for (const value of [undefined, null, false, 0]) {
        for (const fault of [null, 'member', 'first', 'fallback', 'observe', 'items acquire', 'items next',
          'items done', 'items value', 'keys acquire', 'keys next', 'keys done', 'keys value', 'original', 'replacement']) {
          assert.deepEqual(observeFields(emitted, value, fault), observeFields(original, value, fault),
            `${name}-${api}-O${level}: ${String(value)} / ${fault}`);
        }
      }
    }
  }
  const object = '{first: host.first(), badge: {count: host.n, params: []}, title: host.state?.get() + "!"}';
  const group = `new Group({name: "g"}, [new Entry(${object}), new Entry(${object})])`;
  const nestedObjects = {
    bareObject: `return [...items, ${object}];`,
    objectArgument: `return [...items, new Entry(${object})];`,
    nestedConstructors: `return [...items, ${group}, ...tail];`,
    directSelectedField: `return [...items, ${object.replace(' + "!"', '')}];`,
    protectedObject: `try { return [...items, ${group}]; } catch (error) { return host.handle(error); }`,
    observedObject: `const shared = {first: host.first(), badge: {count: host.n}, title: host.state?.get()};
      host.observe(shared); return [...items, shared, shared];`,
    nullishLeftElement: 'return [...items, host.state?.get() ?? host.first(), ...tail];',
    andLeftElement: 'return [...items, host.state?.get() && host.first(), ...tail];',
    orLeftElement: 'return [...items, host.state?.get() || host.first(), ...tail];',
    nullishLeftFields: `return [...items, {first: host.state?.get()},
      {next: host.n, last: host.state?.get() ?? host.first()}, ...tail];`,
    repeatedLogicalLeft: `return [...items, host.state?.get() ?? host.first(),
      host.state?.get() ?? host.first(), ...tail];`,
    observedLogicalLeft: `const selected = host.state?.get();
      host.observeSelection(selected); return [...items, selected ?? host.first(), ...tail];`,
    nestedNullishFallback: 'return [...items, host.state?.get() ?? host.nested?.get() ?? host.first(), ...tail];',
  };
  for (const [name, body] of Object.entries(nestedObjects)) {
    const source = join(directory, `${name}.mjs`);
    writeFileSync(source, `export function run(items, tail, host, Entry, Group) { ${body} }`);
    const original = (await import(pathToFileURL(source))).run;
    for (const level of [0, 1, 2]) {
      const emitted = await decompile(source, name, level, 18);
      const states = name === 'nestedNullishFallback' ? [false, true, 'both'] : [false, true];
      const faults = [null, 'first iterator', 'first next', 'first done', 'first value',
        'first', 'n', 'state', 'get', 'convert', 'Entry', 'Group', 'tail iterator',
        'tail next', 'tail done', 'tail value', 'observe', 'observe selection'];
      if (name === 'nestedNullishFallback') faults.push('nested state', 'nested get');
      for (const absent of states) {
        for (const fault of faults) {
          assert.deepEqual(observeNestedObject(emitted, absent, fault),
            observeNestedObject(original, absent, fault), `${name}-O${level}: ${absent} / ${fault}`);
        }
      }
    }
  }
  const element = 'host.state?.get() ?? host.first()';
  const fallback = 'host.state?.get() ?? host.nested?.get() ?? host.first()';
  const memberArray = `[...items, ${element}, ...tail]`;
  const memberArrays = {
    directMemberArray: `return host.send(${memberArray});`,
    nestedMemberArrayFallback: `return host.send([...items, ${fallback}, ...tail]);`,
    beforeMemberArray: `return host.send(host.one(), ${memberArray});`,
    afterMemberArray: `return host.send(${memberArray}, host.one());`,
    stagedMemberArrayField: `return host.send([...items, {first: host.one(), last: ${fallback}}, ...tail]);`,
    parallelMemberArrays: `return host.send([...items, ${element}], [...tail, ${element}]);`,
    nestedMemberArrays: `return host.send([...[host.one(), ...items, ${element}], ...tail]);`,
    constructedMemberArray: `return host.send(new Entry(${memberArray}));`,
    earlierArray: `const args = ${memberArray}; return host.send(args);`,
    escapedArray: `const args = ${memberArray}; host.observeArgument(args); return host.send(args);`,
  };
  const memberFaults = [null, 'get original', 'get replacement', 'one', 'first iterator',
    'first next', 'first done', 'first value', 'state', 'get', 'first', 'nested state',
    'nested get', 'Entry', 'tail iterator', 'tail next', 'tail done', 'tail value',
    'call original', 'call replacement', 'observe argument'];
  for (const [name, body] of Object.entries(memberArrays)) {
    const source = join(directory, `${name}.mjs`);
    writeFileSync(source, `export function run(items, tail, host, Entry) { ${body} }`);
    const original = (await import(pathToFileURL(source))).run;
    for (const level of [0, 1, 2]) {
      const emitted = await decompile(source, name, level, 18);
      for (const absent of [false, true, 'both']) {
        for (const replace of [false, true]) {
          for (const fault of memberFaults) {
            assert.deepEqual(observeNestedObject(emitted, absent, fault, replace),
              observeNestedObject(original, absent, fault, replace),
              `${name}-O${level}: ${absent} / ${replace} / ${fault}`);
          }
        }
      }
    }
  }
  const retained = 'let value; if (select) value = box.left(); else value = box.right();';
  const spread = 'return out.consume(...source.make(source, value, box.last, tail));';
  const afterChoice = 'return out.consume(select ? 0 : 1, ...source.make(source, value, box.last, tail));';
  const phiReads = {
    selectedSibling: [true, `${retained} await tail; ${afterChoice}`, true],
    protectedSibling: [false, `${retained} try { ${afterChoice} } catch (error) { return error; }`, true],
    asyncPhiBeforeAwait: [true, `${retained} await tail; ${spread}`],
    asyncPhiAfterAwait: [true, `await tail; ${retained} ${spread}`],
    conditionalPhi: [true, `const value = select ? box.left() : box.right(); await tail; ${spread}`],
    caughtPhi: [false, `${retained} try { ${spread} } catch (error) { return error; }`],
    finalizedPhi: [true, `${retained} try { ${spread} } finally { box.end(value); }`],
  };
  for (const [name, [async, body, prefix]] of Object.entries(phiReads)) {
    const source = join(directory, `${name}.mjs`);
    writeFileSync(source, `export ${async ? 'async ' : ''}function run(out, source, box, select, tail) { ${body} }`);
    const original = (await import(pathToFileURL(source))).run;
    for (const api of [12, 18]) for (const level of [0, 1, 2]) {
      const emitted = await decompile(source, name, level, api);
      for (const select of [false, true]) for (const fault of [null, 'out', 'source', 'last', 'make',
        'iterator', 'next', 'call', 'left', 'right', 'replace']) {
        assert.deepEqual(await observePhiCall(emitted, select, fault, prefix), await observePhiCall(original, select, fault, prefix),
          `${name}-${api}-O${level}: ${select} / ${fault}`);
      }
    }
  }
  for (const [name, expression] of [
    ['selectedReceiver', '(input.items ?? []).map(input.project)'],
    ['selectedKey', '(input.items ?? [])[input.key](input.project)'],
    ['separateReceiver', 'input.other.map(input.items ?? [])'],
  ]) {
    const source = join(directory, `${name}.mjs`);
    writeFileSync(source, `export function run(out, input) {
      try { return out.consume(3, ...${expression}); } catch (error) { return error; }
    }`);
    const original = (await import(pathToFileURL(source))).run;
    const observe = (run, missing, fault) => {
      const events = [];
      const event = key => {
        events.push(key);
        if (key === fault) throw key;
      };
      const items = {
        get map() {
          event('lookup');
          return function(project) {
            assert.equal(this, items);
            event('map');
            return [project(4)];
          };
        },
      };
      const other = {map(value) { assert.equal(this, other); return [value === items]; }};
      const input = {
        other,
        get items() { event('items'); return missing ? null : items; },
        get key() { event('key'); return 'map'; },
        get project() {
          event('project');
          Object.defineProperty(items, 'map', {value() { event('replacement'); }});
          return n => n + 1;
        },
      };
      const out = {get consume() {
        event('outer');
        return function(...args) { assert.equal(this, out); event('consume'); return args; };
      }};
      return [run(out, input), events];
    };
    for (const level of [0, 1, 2]) {
      const emitted = await decompile(source, name, level, 18);
      for (const missing of [true, false])
        for (const fault of [null, 'outer', 'items', 'lookup', 'key', 'project', 'map', 'consume'])
          assert.deepEqual(observe(emitted, missing, fault), observe(original, missing, fault), name);
    }
  }
  const callSuffixes = [
    ['protectedCallSuffix', '', `try {
      return [...out.send(out.first, absent ? input.left() : input.right(), state.other(input), out.last)];
    } catch (error) { return error; }`],
    ['resumedCallSuffix', 'async ', `await start();
      return [...out.send(out.first, input.item ?? state.fallback(), state[state.key()](input), out.last)];`],
  ];
  let suffixComparisons = 0;
  for (const [name, modifier, body] of callSuffixes) {
    const source = join(directory, `${name}.mjs`);
    writeFileSync(source, `export ${modifier}function run(out, input, state, absent, start) { ${body} }`);
    const original = (await import(pathToFileURL(source))).run;
    for (const api of [18, 24]) for (const level of [0, 1, 2]) {
      const emitted = await decompile(source, name, level, api);
      for (const absent of [false, true]) for (const replace of [false, true]) {
        for (const fault of [null, 'await', 'send lookup', 'first', 'item', 'left', 'right',
          'fallback', 'key', 'other lookup', 'other call', 'last', 'send', 'iterator', 'next', 'done', 'value']) {
          assert.deepEqual(await observeArrayCallSuffix(emitted, absent, fault, replace),
            await observeArrayCallSuffix(original, absent, fault, replace),
            `${name}-${api}-O${level}: ${absent} / ${fault} / ${replace}`);
          ++suffixComparisons;
        }
      }
    }
  }
  console.log(`${suffixComparisons} spread call suffix behavior comparisons`);
  const dependency = 'array-bindings.mjs';
  writeFileSync(join(directory, dependency), `
    export const bindings = { current: undefined };
    export function emit(...values) { return bindings.current.invoke(...values); }
  `);
  const choice = 'select ? receiver.left() : receiver.right()';
  const callPrefixes = [
    ['earlierMemberArguments', '', `receiver.emit(bindings.current.options.code, bindings.current.status, ${choice})`],
    ['earlierComputedArgument', '', `receiver.emit(bindings.current.options[key()], ${choice})`],
    ['earlierPlainArgument', '', `emit(bindings.current.options.code, ${choice})`],
    ['retainedEarlierArgument', 'const saved = bindings.current.options.code;', `receiver.emit(saved, ${choice})`],
    ['laterMemberArgument', '', `receiver.emit(${choice}, bindings.current.options.code)`],
  ];
  let prefixComparisons = 0;
  for (const [name, before, expression] of callPrefixes) {
    const source = join(directory, `${name}.mjs`);
    writeFileSync(source, `
      import { bindings, emit } from './${dependency}';
      export function run(receiver, state, start, select, key) {
        bindings.current = state;
        try {
          ${before}
          return [...start, ${expression}];
        } catch (error) { return error; }
      }
    `);
    const original = (await import(pathToFileURL(source))).run;
    for (const api of [18, 24]) for (const level of [0, 1, 2]) {
      const emitted = await decompile(source, name, level, api, dependency);
      for (const select of [false, true]) for (const replace of [false, true]) {
        for (const fault of [null, 'spread', 'callee', 'options', 'code', 'key conversion',
          'status', 'left', 'right', 'member call', 'plain call']) {
          assert.deepEqual(observeArrayCallPrefix(emitted, select, fault, replace),
            observeArrayCallPrefix(original, select, fault, replace),
            `${name}-${api}-O${level}: ${select} / ${fault} / ${replace}`);
          ++prefixComparisons;
        }
      }
    }
  }
  console.log(`${prefixComparisons} spread call prefix behavior comparisons`);
  for (const count of [200, 201, 400, 800]) {
    const name = `chainedSeries${count}`;
    const source = join(directory, `${name}.mjs`);
    const elements = Array(count).fill('next()?.value ?? fallback()').join(', ');
    writeFileSync(source, `export function run(items, next, fallback) {
      return [...items, ${elements}];
    }`);
    const emitted = await decompile(source, name, 2, 18);
    let reads = 0;
    let fallbacks = 0;
    const next = () => {
      const index = ++reads;
      return index % 2 ? {value: index} : null;
    };
    assert.deepEqual(emitted([-1], next, () => -(++fallbacks)),
      [-1, ...Array.from({length: count}, (_, index) => index % 2 ? -(index + 1) / 2 : index + 1)]);
    assert.equal(reads, count);
    assert.equal(fallbacks, Math.floor(count / 2));
  }
  for (const count of [200, 201, 400, 800]) {
    const name = `series${count}`;
    const source = join(directory, `${name}.mjs`);
    const elements = Array(count).fill('value ?? fallback()').join(', ');
    writeFileSync(source, `export async function run(value, fallback, rest) {
      try { return [${elements}, ...rest]; } catch (error) { return error; }
    }`);
    for (const level of count === 800 ? [1, 2] : [0, 1, 2]) {
      const emitted = await decompile(source, name, level);
      let next = 0;
      assert.deepEqual(await emitted(null, () => ++next, [-1]),
        [...Array.from({ length: count }, (_, index) => index + 1), -1]);
      assert.deepEqual(await emitted(0, () => { throw Error('unselected fallback'); }, [-1]),
        [...Array(count).fill(0), -1]);
    }
  }
} finally {
  rmSync(directory, { recursive: true, force: true });
}
