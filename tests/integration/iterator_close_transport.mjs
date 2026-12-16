// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, compiler] = process.argv.slice(2);
const root = mkdtempSync(join(tmpdir(), 'abcd-iterator-close-transport-'));
const variants = {
  carryItem: `export function select(values, check) {
    let result = 0, previous = 0;
    outer: for (let i = 0; i < 2; i++) {
      for (const item of values) {
        if (check(item, i)) { result = item; continue outer; }
        previous = item;
      }
    }
    return [result, previous];
  }`,
  carryPrevious: `export function select(values, check) {
    let result = 1, previous = 2;
    outer: for (let i = 0; i < 3; i++) {
      for (const item of values) {
        if (check(item, i)) {
          const saved = previous;
          const copy = saved;
          result = copy; previous = item;
          continue outer;
        }
        previous = item;
      }
    }
    return [result, previous];
  }`,
  returnNullish: `export function select(values, check) {
    for (const item of values) {
      if (check(item)) return item.value ?? '';
    }
    return '';
  }`,
  returnConditional: `export function select(values, check) {
    for (const item of values) {
      if (check(item)) return item.flag ? item.left : item.right;
    }
    return 0;
  }`,
  returnOptional: `export function select(values, check) {
    for (const item of values) {
      if (check(item)) return item.value?.field ?? '';
    }
    return '';
  }`,
  returnThroughCatch: `export function select(values, check) {
    try {
      for (const item of values) {
        if (check(item)) return item.flag ? item.left : item.right;
      }
    } catch (failure) { return failure; }
    return 0;
  }`,
  returnBigInt: `export function select(values, check) {
    try {
      for (const item of values) {
        const mask = 18446744073709551615n;
        if (check(item, mask)) return mask;
      }
    } catch (failure) { return failure; }
    return 0n;
  }`,
};

// The O2 exhaustion edge reads a materialized loop-carried value before
// joining two break routes. In the second form both carried values stay live
// and the backedge swaps them before the next iteration.
const exhaustion = {
  carry: 'left = right; right = item;',
  swap: 'const saved = left; left = right; right = saved;',
};

const nested = `export function select(values, check) {
  let saved = 0;
  try {
    for (const row of values) {
      saved = row;
      for (const cell of row) check(cell);
    }
  } catch (error) { check(saved, error); }
  return saved;
}`;

const cyclicTransport = [
  [false, `for (const item of items) {
    let saved = item, remaining = count;
    while (remaining-- > 0) if (visit(saved)) saved = item;
    visit(saved);
  }`],
  [false, `for (const item of items) {
    let saved = item, remaining = count;
    while (remaining-- > 0) {
      try { visit(saved); } catch (error) { saved = item; visit(error); }
    }
    visit(saved);
  }`],
  [true, `for (const item of items) {
    let saved = item;
    for (const step of count) {
      if (visit(saved, step)) saved = item;
      else visit(saved);
    }
    visit(saved);
  }`],
  [true, `for (const item of items) {
    let saved = item;
    for (const step of count) {
      try { visit(saved, step); } catch (error) { saved = item; visit(error); }
    }
    visit(saved);
  }`],
  [false, `let saved = null;
  for (const item of items) {
    for (let i = 0; i < count; ++i) if (visit(saved)) saved = item;
    visit(saved);
  }`],
  [false, `for (const item of items) {
    let saved = item, remaining = count;
    while (remaining-- > 0) if (visit(saved)) saved = count;
    visit(saved);
  }`],
];

function transportTrace(select, nested, size, tripCount, throwAt, closeFails) {
  const events = [];
  function iterable(tag, values) {
    return { [Symbol.iterator]() {
      const iterator = values[Symbol.iterator]();
      events.push([tag, 'acquire']);
      return {
        next() { events.push([tag, 'next']); return iterator.next(); },
        return() {
          events.push([tag, 'close']);
          if (closeFails) throw `${tag}:close`;
          return {};
        },
      };
    } };
  }
  const items = Array.from({ length: size }, () => ({}));
  const fault = {};
  const identify = value => value === fault ? 'fault' : items.includes(value) ? items.indexOf(value) : value;
  const count = nested ? iterable('inner', Array.from({ length: tripCount }, (_, index) => index)) : tripCount;
  let calls = 0;
  try {
    select(iterable('outer', items), count, (value, ...rest) => {
      events.push(['visit', identify(value), ...rest]);
      if (calls++ === throwAt) throw fault;
      return calls % 2 === 1;
    });
  } catch (exception) {
    events.push(['throw', identify(exception)]);
  }
  return events;
}

function nestedTrace(select, fault, closeFault) {
  const events = [];
  const failure = new Error('original');
  const closing = new Error('close');
  const note = (event, error = failure) => {
    events.push(event);
    if (event === fault || event === closeFault) throw error;
  };
  const iterable = (tag, items) => ({tag, [Symbol.iterator]() {
    note(`${tag}:acquire`);
    let index = 0;
    const iterator = {
      get next() {
        note(`${tag}:next-get`);
        return function () {
          assert.equal(this, iterator);
          const step = index++;
          note(`${tag}:next-${step}`);
          if (fault === `${tag}:result-${step}`) return 1;
          return {
            get done() { note(`${tag}:done-${step}`); return step >= items.length; },
            get value() { note(`${tag}:value-${step}`); return items[step]; },
          };
        };
      },
      get return() {
        note(`${tag}:close-get`, closing);
        return function () { assert.equal(this, iterator); note(`${tag}:close`, closing); return {}; };
      },
    };
    return iterator;
  }});
  const first = iterable('first', [1, 2]);
  const second = iterable('second', [3, 4]);
  const identify = value => value === first ? 'first' : value === second ? 'second' : value;
  const result = select(iterable('outer', [first, second]), (...args) => {
    if (args.length === 1) return note(`body:${args[0]}`);
    const [saved, error] = args;
    events.push(['catch', identify(saved), error === failure ? 'original' : error === closing ? 'close' : error.name]);
  });
  return {events, result: identify(result)};
}

function trace(select, length, selectAt, failAt, outcome) {
  const events = [];
  const bodyError = new RangeError('body');
  const closeError = new URIError('close');
  const right = {};
  const left = {get field() { events.push('get field'); return right; }};
  const items = Array.from({length}, (_, index) => ({
    get value() {
      events.push('get value');
      return [left, null, undefined][index];
    },
    get flag() { events.push('get flag'); return index !== 1; },
    get left() {
      events.push('get left');
      if (index === 2) throw bodyError;
      return left;
    },
    get right() { events.push('get right'); return right; },
  }));
  const values = {[Symbol.iterator]() {
    events.push('acquire');
    let at = 0;
    const iterator = {get next() {
      events.push('get next');
      return function () {
        events.push(['next', this === iterator, at]);
        return at < items.length ? {done: false, value: items[at++]} : {done: true};
      };
    }};
    if (outcome !== 'missing') Object.defineProperty(iterator, 'return', {get() {
      events.push('get return');
      if (outcome === 'getter throws') throw closeError;
      if (outcome === 'null') return null;
      return function () {
        events.push(['return', this === iterator]);
        if (outcome === 'call throws') throw closeError;
        return outcome === 'primitive' ? 1 : {};
      };
    }});
    return iterator;
  }};
  const identify = value => {
    if (items.includes(value)) return items.indexOf(value) + 10;
    if (value === left) return ['object', 'left'];
    if (value === right) return ['object', 'right'];
    if (value === bodyError) return ['error', 'body'];
    if (value === closeError) return ['error', 'close'];
    if (value instanceof Error) return ['error', value.name];
    return value;
  };
  try {
    let calls = 0;
    const result = select(values, (item, iteration) => {
      events.push(['check', identify(item), iteration]);
      if (++calls === failAt) throw bodyError;
      return selectAt === identify(item) - 10;
    });
    events.push(['result', Array.isArray(result) ? result.map(identify) : identify(result)]);
  } catch (error) {
    events.push(['throw', error.name, error === bodyError, error === closeError]);
  }
  return events;
}

const nestedBreakBody = `for (const x of items) {
  for (const y of child(x)) {
    if (take(y)) { TRANSFER }
    mark(y);
  }
  mark(x);
}`;
const nestedBreaks = {
  two: `exit: ${nestedBreakBody.replace('TRANSFER', 'saved = y; break exit;')}`,
  three: `exit: ${nestedBreakBody.replace('    if (take(y)) { TRANSFER }', `
    for (const z of child(y)) {
      if (take(z)) { saved = z; break exit; }
      mark(z);
    }`)}`,
  enclosingWhile: `exit: while (take(saved)) {
    ${nestedBreakBody.replace('TRANSFER', 'saved = y; break exit;')}
    mark(earlier);
  }`,
  parallel: `exit: ${nestedBreakBody.replace('TRANSFER',
    'const prior = saved; saved = y; earlier = prior; break exit;')}`,
  alternatives: `exit: ${nestedBreakBody.replace('TRANSFER',
    'if (take(x)) { saved = x; break exit; } saved = y; break exit;')}`,
};

function observeNestedBreak(select, size, innerSize, decisions, failureAt, outerClose, innerClose) {
  const events = [];
  const bodyError = new Error('body');
  const closingErrors = new Map();
  const identity = value => value?.id ?? value;
  let decision = 0;
  const note = event => {
    events.push(event);
    if (event === failureAt) throw bodyError;
  };
  const iterable = (parent, end, level) => {
    const tag = parent?.id ?? 'outer';
    const close = level === 0 ? outerClose : innerClose;
    const closingError = new Error(`${tag}:close`);
    closingErrors.set(closingError, closingError.message);
    return { [Symbol.iterator]() {
      note(`${tag}:acquire`);
      let index = 0;
      const iterator = {
        get next() {
          note(`${tag}:get-next`);
          return function () {
            assert.equal(this, iterator);
            const at = index++;
            note(`${tag}:next:${at}`);
            return {
              get done() { note(`${tag}:done:${at}`); return at >= end; },
              get value() { note(`${tag}:value:${at}`); return {id: `${tag}.${at}`, level}; },
            };
          };
        },
      };
      if (close !== 'missing') Object.defineProperty(iterator, 'return', {
        get() {
          events.push(`${tag}:get-return`);
          if (close === 'lookup') throw closingError;
          if (close === 'null') return null;
          return function () {
            assert.equal(this, iterator);
            assert.equal(arguments.length, 0);
            events.push(`${tag}:return`);
            if (close === 'call') throw closingError;
            return close === 'primitive' ? 9 : {};
          };
        },
      });
      return iterator;
    } };
  };
  try {
    const result = select(iterable(null, size, 0), value => {
      note(`${value.id}:child`);
      return iterable(value, innerSize, value.level + 1);
    }, value => {
      note(`${identity(value)}:take`);
      return decisions.includes(decision++);
    }, value => note(`${identity(value)}:mark`));
    events.push(['return', result.map(identity)]);
  } catch (error) {
    events.push(['throw', error === bodyError ? 'body' : (closingErrors.get(error) ?? error.name)]);
  }
  return events;
}

const forwardedSnapshots = {
  returns: ['for (const entry of row.metadata)', 'return result;'],
  breaks: ['for (const entry of row.metadata)', 'break outer;'],
  retains: [
    'let entries; try { entries = row.metadata; } catch (error) { throw error; } for (const entry of entries)',
    'if (take()) return result;',
  ],
  multipleEntries: [
    'let entries; try { entries = row.alternate ? row.otherMetadata : row.metadata; } catch (error) { throw error; } for (const entry of entries)',
    'if (take()) return result;',
  ],
  nestedHandlers: [
    'let entries; try { try { entries = row.metadata; } catch (error) { throw error; } } catch (error) { throw error; } for (const entry of entries)',
    'return result;',
  ],
  effectfulHandler: [
    'let entries; try { entries = row.metadata; } catch (error) { result = row.fallback; throw error; } for (const entry of entries)',
    'return result;',
  ],
  withoutSnapshot: ['for (const entry of row.metadata)', 'return entry.value;'],
};

async function observeFlatClose(select, length, failAt, closeFails) {
  const events = [];
  const bodyError = {}, closeError = {};
  const seed = {}, items = Array.from({length}, () => ({}));
  const identify = value => value === bodyError ? 'body error' : value === closeError ? 'close error' :
    value === seed ? 'seed' : items.indexOf(value);
  let calls = 0;
  const itemsSource = {[Symbol.iterator]() {
    let index = 0;
    return {
      next() { events.push(['next', index]); return index < length ? {value: items[index++]} : {done: true}; },
      return() {
        events.push(['close']);
        if (closeFails) throw closeError;
        return {};
      },
    };
  }};
  const touch = (value, ...caught) => {
    if (caught.length) {
      events.push(['catch', identify(value), identify(caught[0])]);
      return;
    }
    events.push(['touch', identify(value)]);
    if (calls++ === failAt) throw bodyError;
    return items.indexOf(value) % 2 === 0;
  };
  const result = await select(itemsSource, touch, seed);
  return {events, result: identify(result)};
}

function observeForwardedSnapshot(select, size, selectIndex, stop, injected, closes) {
  const events = [];
  const bodyError = {};
  const closeErrors = new Map();
  const names = new Map([[bodyError, 'injected']]);
  function value(name) {
    const token = {};
    names.set(token, name);
    return token;
  }
  function visit(site) {
    events.push(site);
    if (site === injected) throw bodyError;
  }
  function iterable(tag, values, mode) {
    return { [Symbol.iterator]() {
      visit(`${tag}:acquire`);
      let index = 0;
      const iterator = {
        get next() {
          visit(`${tag}:next-get`);
          return function () {
            events.push([`${tag}:next-receiver`, this === iterator]);
            const current = index++;
            visit(`${tag}:next:${current}`);
            return {
              get done() { visit(`${tag}:done:${current}`); return current >= values.length; },
              get value() { visit(`${tag}:value:${current}`); return values[current]; },
            };
          };
        },
        get return() {
          visit(`${tag}:close-get`);
          if (mode === 'missing') return undefined;
          if (mode === 'lookup') throw closeErrors.get(tag);
          return function () {
            events.push([`${tag}:close-receiver`, this === iterator]);
            if (mode === 'call') throw closeErrors.get(tag);
            return mode === 'primitive' ? 1 : {};
          };
        },
      };
      closeErrors.set(tag, value(`${tag}:close-error`));
      return iterator;
    } };
  }
  const rows = Array.from({length: size}, (_, row) => {
    const leaves = [0, 1].map(leaf => {
      const saved = value(`row:${row}:leaf:${leaf}`);
      return {
        get name() { visit(`row:${row}:name:${leaf}`); return leaf; },
        get value() { visit(`row:${row}:result:${leaf}`); return saved; },
      };
    });
    const fallback = value(`row:${row}:fallback`);
    return {
      get moduleName() { visit(`row:${row}:module`); return row === 1 ? 'skip' : 'selected'; },
      get alternate() { visit(`row:${row}:alternate`); return row === 2; },
      get metadata() { visit(`row:${row}:metadata`); return iterable(`inner:${row}`, leaves, closes[1]); },
      get otherMetadata() { visit(`row:${row}:other`); return iterable(`inner:${row}`, leaves, closes[1]); },
      get fallback() { visit(`row:${row}:fallback`); return fallback; },
    };
  });
  const target = {
    get metadataArray() { visit('metadataArray'); return iterable('outer', rows, closes[0]); },
  };
  const identify = item => names.get(item) ?? (item instanceof TypeError ? 'TypeError' : item);
  let attempts = 0;
  try {
    const result = select(target, 'selected', selectIndex,
      (state, error) => events.push(['catch', identify(state), identify(error)]),
      () => { visit('predicate'); return attempts++ === stop; });
    return {events, result: identify(result)};
  } catch (error) {
    return {events, thrown: identify(error)};
  }
}


try {
  let cases = 0;
  const recover = async (name, source, optimization, api = 12, optimizeTryCatch = false) => {
    const input = join(root, name + '.js');
    writeFileSync(input, source);
    const output = join(root, `${name}-API${api}-O${optimization}`);
    const abc = output + '.abc';
    execFileSync(compiler, ['--module', '--merge-abc', `--target-api-version=${api}`,
      `--opt-level=${optimization}`, ...(optimizeTryCatch ? ['--opt-try-catch-func'] : []),
      `--output=${abc}`, input]);
    execFileSync(engine, [abc, output, '--value-source', '--debug-artifacts', '--workers', '8']);
    const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
    const record = manifest.records.find(item => item.source_status !== 2);
    assert.ok(record?.source_complete, `${name}/O${optimization} ${JSON.stringify(record?.source_failure)}`);
    return (await import(pathToFileURL(join(output, record.source)))).select;
  };
  const observeExitOnly = (run, [size, innerSize, decisions, failAt, outerClose, innerClose]) =>
    observeNestedBreak((groups, select, done, use) => {
      const result = run(groups, group => group.id !== 'outer.0', select, done, use, value => {
        use(value);
        return value;
      });
      return [result];
    }, size, innerSize, decisions, failAt, outerClose, innerClose);
  // The inner loop has a backedge, but none of its completions can return
  // to the outer latch. Its close still precedes the outer close on return.
  for (const [name, body] of Object.entries({
    plain: 'if (done(item)) return result(item); use(item);',
    rethrow: 'try { if (done(item)) return result(item); use(item); } catch (error) { throw error; }',
  })) {
    const source = `export function select(groups, eligible, children, done, use, result) {
      for (const group of groups) {
        if (!group) return false;
        if (!eligible(group)) continue;
        for (const item of children(group)) { ${body} }
        return result(group);
      }
      return false;
    }`;
    const {select: expected} = await import('data:text/javascript,' + encodeURIComponent(source));
    for (const optimization of [0, 1, 2]) {
      const actual = await recover(`exit-only-child-${name}`, source, optimization, 24);
      for (const [size, innerSize, decisions] of [[0, 0, []], [1, 1, []], [3, 0, []], [3, 2, []], [3, 2, [0]], [3, 2, [1]]])
        for (const fail of [undefined, 'outer.1:child', 'outer.1:next:0', 'outer.1.0:mark', 'outer.1.0:take'])
          for (const [outer, inner] of [['object', 'object'], ['lookup', 'call'], ['call', 'object'],
            ['object', 'lookup'], ['missing', 'primitive'], ['null', 'missing']]) {
            const input = [size, innerSize, decisions, fail, outer, inner];
            assert.deepEqual(observeExitOnly(actual, input), observeExitOnly(expected, input),
              `${name}/O${optimization}/${JSON.stringify(input)}`);
            cases++;
          }
    }
  }
  for (const [name, source] of Object.entries(variants)) {
    const expected = (await import('data:text/javascript,' + encodeURIComponent(source))).select;
    for (const optimization of [0, 1, 2]) {
      const actual = await recover(name, source, optimization);
      for (const length of [0, 1, 3])
        for (const at of [-1, 0, 1, 2])
          for (const fail of [0, 1, 2, 3])
            for (const outcome of ['object', 'missing', 'null', 'primitive', 'getter throws', 'call throws']) {
              assert.deepEqual(trace(actual, length, at, fail, outcome), trace(expected, length, at, fail, outcome),
                `${name}/O${optimization}/${length}/${at}/${fail}/${outcome}`);
              cases++;
            }
    }
  }
  for (const [name, update] of Object.entries(exhaustion)) {
    const source = `export function select(items, choose, first, second, active) {
      let left = first, right = second;
      if (active) {
        for (const item of items) {
          if (!item) continue;
          if (choose(item) === 1) { left = right; break; }
          if (choose(item) === 2) { right = item; break; }
          ${update}
        }
      }
      return [left, right];
    }`;
    const expected = (await import('data:text/javascript,' + encodeURIComponent(source))).select;
    const first = {initial: 'left'}, second = {initial: 'right'};
    const route = (select, active, mode) => (values, check) =>
      select(values, item => check(item) ? mode : 0, first, second, active);
    for (const api of [12, 18]) for (const optimization of [0, 1, 2]) {
      const actual = await recover(`exhaustion-${name}`, source, optimization, api);
      for (const active of [false, true]) for (const mode of [1, 2]) {
        const recovered = route(actual, active, mode), original = route(expected, active, mode);
        for (const length of [0, 1, 3]) for (const at of [-1, 0, 1, 2])
          for (const fail of [0, 1, 2]) for (const outcome of ['object', 'missing', 'null', 'primitive', 'getter throws', 'call throws']) {
            assert.deepEqual(trace(recovered, length, at, fail, outcome), trace(original, length, at, fail, outcome),
              `exhaustion-${name}/API${api}/O${optimization}/${active}/${mode}/${length}/${at}/${fail}/${outcome}`);
            cases++;
          }
      }
    }
  }
  const expected = (await import('data:text/javascript,' + encodeURIComponent(nested))).select;
  const faults = [undefined, 'outer:acquire', 'outer:next-1', 'body:3'];
  for (const tag of ['first', 'second']) for (const event of ['acquire', 'next-get', 'next-0',
    'result-0', 'done-0', 'value-0', 'next-1', 'done-1', 'value-1', 'next-2']) faults.push(`${tag}:${event}`);
  for (const api of [12, 18]) for (const optimization of [0, 1, 2]) {
    const actual = await recover('nested', nested, optimization, api);
    for (const fault of faults) for (const close of [undefined, 'outer:close-get', 'outer:close', 'second:close']) {
      assert.deepEqual(nestedTrace(actual, fault, close), nestedTrace(expected, fault, close),
        `nested/API${api}/O${optimization}/${fault}/${close}`);
      cases++;
    }
  }
  for (const [index, [nestedLoop, body]] of cyclicTransport.entries()) {
    const source = `export function select(items, count, visit) {\n${body}\n}`;
    const expected = (await import('data:text/javascript,' + encodeURIComponent(source))).select;
    for (const api of [12, 18]) for (const optimization of [0, 1, 2]) {
      const actual = await recover(`cyclic${index}`, source, optimization, api);
      for (const size of [0, 1, 3]) for (const count of [0, 1, 3])
        for (const throwAt of [-1, 0, 2, 5]) for (const closeFails of [false, true]) {
          assert.deepEqual(transportTrace(actual, nestedLoop, size, count, throwAt, closeFails),
            transportTrace(expected, nestedLoop, size, count, throwAt, closeFails),
            `cyclic${index}/API${api}/O${optimization}/${size}/${count}/${throwAt}/${closeFails}`);
          cases++;
        }
    }
  }
  for (const [name, body] of Object.entries(nestedBreaks)) {
    const source = `export function select(items, child, take, mark) {
      let saved = 1, earlier = 2;
      ${body}
      return [saved, earlier];
    }`;
    const expected = (await import('data:text/javascript,' + encodeURIComponent(source))).select;
    for (const api of [12, 18, 24]) for (const optimization of [0, 1, 2]) {
      const actual = await recover(`nested-break-${name}`, source, optimization, api, true);
      for (const size of [0, 1, 3]) for (const innerSize of [0, 1, 3])
        for (const decisions of [[], [0], [1], [0, 1], [0, 2], [0, 1, 2]])
          for (const failureAt of [undefined, 'outer.0:child', 'outer.0:done:0', 'outer.0.0:mark'])
            for (const [outer, inner] of [['object', 'object'], ['missing', 'null'], ['null', 'missing'],
              ['lookup', 'object'], ['object', 'lookup'], ['object', 'primitive'],
              ['call', 'lookup'], ['object', 'call']]) {
              const input = [size, innerSize, decisions, failureAt, outer, inner];
              assert.deepEqual(observeNestedBreak(actual, ...input), observeNestedBreak(expected, ...input),
                `${name}/API${api}/O${optimization}/${JSON.stringify(input)}`);
              cases++;
            }
    }
  }
  // The catch reads the state which reached the original throw. A second
  // failure during iterator closing must retain the pending exception.
  let flatCloseCases = 0;
  for (const asynchronous of [false, true]) {
    for (const [kind, handler] of [['rethrow', 'throw error;'], ['write', 'saved = flag; throw error;']]) {
      const source = `export ${asynchronous ? 'async ' : ''}function select(input, touch, flag) {
        let saved = flag;
        try {
          const values = ${asynchronous ? 'await input' : 'input'};
          for (const item of values) {
            try {
              if (touch(item)) { saved = item; touch(item); }
              else { saved = flag; touch(flag); }
            } catch (error) { ${handler} }
          }
        } catch (error) { touch(saved, error); }
        return saved;
      }`;
      const expected = (await import('data:text/javascript,' + encodeURIComponent(source))).select;
      const name = `flat-close-${asynchronous ? 'async' : 'sync'}-${kind}`;
      for (const optimization of [0, 1, 2]) {
        const actual = await recover(name, source, optimization, 18, true);
        for (const length of [0, 1, 3]) for (const fault of [-1, 0, 1, 2, 3, 4, 5])
          for (const closeFails of [false, true]) {
            const args = [length, fault, closeFails];
            assert.deepEqual(await observeFlatClose(actual, ...args), await observeFlatClose(expected, ...args),
              `${name}/O${optimization}/${length}/${fault}/${closeFails}`);
            ++flatCloseCases;
          }
      }
    }
  }
  console.log(JSON.stringify({flatCloseCases}));
  let forwardingCases = 0;
  for (const [name, [head, completion]] of Object.entries(forwardedSnapshots)) {
    const remembers = name !== 'withoutSnapshot';
    const source = `export function select(target, moduleName, name, observe, take) {
      ${remembers ? "let result = '';" : ''}
      try {
        const items = target.metadataArray;
        outer: for (const row of items) {
          if (row.moduleName !== moduleName) continue;
          ${head} {
            if (entry.name === name) { ${remembers ? 'result = entry.value;' : ''} ${completion} }
          }
        }
      } catch (error) { observe(${remembers ? 'result' : 'undefined'}, error); }
      return ${remembers ? 'result' : "''"};
    }`;
    const expected = (await import('data:text/javascript,' + encodeURIComponent(source))).select;
    for (const api of [12, 18, 24]) for (const optimization of [0, 1, 2]) {
      const actual = await recover(`forwarded-snapshot-${name}`, source, optimization, api, true);
      for (const size of [0, 1, 3]) for (const match of [-1, 0, 1]) for (const stop of [-1, 0, 1])
        for (const fault of [undefined, 'metadataArray', 'row:0:metadata', 'row:2:metadata', 'row:2:other',
          'inner:0:next:0', 'row:0:name:1', 'row:0:result:0', 'predicate'])
          for (const close of [['object', 'object'], ['object', 'lookup'], ['lookup', 'call'],
            ['call', 'object'], ['primitive', 'missing'], ['missing', 'primitive']]) {
            const input = [size, match, stop, fault, close];
            assert.deepEqual(observeForwardedSnapshot(actual, ...input), observeForwardedSnapshot(expected, ...input),
              `${name}/API${api}/O${optimization}/${JSON.stringify(input)}`);
            ++forwardingCases;
          }
    }
  }
  console.log(JSON.stringify({forwardingCases}));
  console.log(JSON.stringify({cases}));
} finally {
  rmSync(root, {recursive: true, force: true});
}
