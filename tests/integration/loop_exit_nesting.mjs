// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {copyFileSync, mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, compiler, fixture] = process.argv.slice(2);
const normal = {0: 3, 1: 4, 2: 1, 4: 2, 6: 1, 7: 2, 8: 2, 9: 2, 10: 2};
const limits = [
  normal, {...normal, 0: 0}, {...normal, 1: 0}, {...normal, 2: 4},
  {...normal, 3: 1}, {...normal, 5: 1}, {...normal, 6: 0}, {...normal, 14: 1},
  {0: 1, 1: 1},
];
const failureSites = ['', 'test:6', 'test:0', 'visit:4', 'visit:8', 'visit:12', 'visit:14', 'visit:16'];

async function observe(fn, allowance, failAt) {
  const counters = new Map();
  const events = [];
  const error = new RangeError('sentinel');
  function event(kind, site) {
    events.push([kind, site]);
    if (`${kind}:${site}` === failAt) throw error;
  }
  const test = site => {
    event('test', site);
    const count = counters.get(site) ?? 0;
    counters.set(site, count + 1);
    return count < (allowance[site] ?? 0);
  };
  const visit = site => {
    event('visit', site);
    return site * 100;
  };
  try {
    events.push(['return', await fn(test, visit)]);
  } catch (caught) {
    events.push(['throw', caught.name, caught === error]);
  }
  return events;
}

function observeNested(fn, [outer, middle, inner, deep, skip], fault) {
  const events = [];
  const thrown = new Error(fault);
  const selected = new Error('selected');
  const event = (name, args, result) => {
    events.push([name, ...args]);
    assert.ok(events.length < 150);
    if (name === fault) throw thrown;
    return result;
  };
  const input = {
    outer(i) { return event('outer', [i], i < outer); },
    middle(i, j) { return event('middle', [i, j], j < middle); },
    inner(i, j, k) { return event('inner', [i, j, k], k < inner); },
    deep(i, j, k, n) { return event('deep', [i, j, k, n], n < deep); },
    skip(i, j, k, n) { return event('skip', [i, j, k, n], n === skip); },
    visit(...args) { event('visit', args); },
    before(...args) { event('before', args); },
    cleanup(...args) { event('cleanup', args); },
    stop(...args) { return event('stop', args, selected); },
    done() { return event('done', [], 'completed'); },
  };
  try {
    const value = fn(input);
    return {value: value === selected ? 'selected' : value, events};
  } catch (error) {
    assert.ok(error === selected || error === thrown);
    return {thrown: error === selected ? 'selected' : fault, events};
  }
}

async function compareNestedTerminals(directory) {
  const variants = [
    ['return', 'if (!x.inner(i,j,k)) return x.stop(i,j,k);', 'middle'],
    ['throw', 'if (!x.inner(i,j,k)) throw x.stop(i,j,k);', 'middle'],
    ['prefix', 'if (!x.inner(i,j,k)) { x.before(i,j,k); return x.stop(i,j,k); }', 'middle'],
    ['outer', 'if (!x.inner(i,j,k)) return x.stop(i,j,k);', 'outer'],
    ['finally', 'try { if (!x.inner(i,j,k)) return x.stop(i,j,k); } finally { x.cleanup(i,j,k); }', 'middle'],
  ];
  let comparisons = 0;
  for (const [name, terminal, owner] of variants) {
    const source = `export function run(x) {
      outer: for (let i = 0; x.outer(i); i++) {
        middle: for (let j = 0; x.middle(i,j); j++) {
          for (let k = 0; ; k++) {
            ${terminal}
            for (let n = 0; x.deep(i,j,k,n); n++) {
              if (x.skip(i,j,k,n)) continue ${owner};
              x.visit(i,j,k,n);
            }
          }
        }
      }
      return x.done();
    }`;
    const original = (await import(`data:text/javascript,${encodeURIComponent(source)}`)).run;
    const input = join(directory, `private-${name}.js`);
    writeFileSync(input, source);
    for (const api of [12, 24]) for (const level of [0, 1, 2]) {
      const label = `${name}-API${api}-O${level}`;
      const output = join(directory, label);
      const abc = `${output}.abc`;
      execFileSync(compiler, ['--module', '--merge-abc', `--target-api-version=${api}`,
        `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const row = records.find(record => record.source_status !== 2);
      if (name === 'finally' && !row?.source_complete) {
        assert.ok(row?.source_failure?.causes.some(cause => cause.domain === 'abcd::source::ExceptionControlError'));
        assert.equal(row.source, undefined, 'a protected terminal needs a proof of cleanup ownership');
        continue;
      }
      assert.ok(row?.source_complete, `${label} ${JSON.stringify(row?.source_failure)}`);
      const recovered = (await import(pathToFileURL(join(output, row.source)))).run;
      for (const limits of [[0, 2, 2, 3, 1], [2, 0, 1, 3, 1], [2, 2, 0, 3, 1],
        [2, 2, 2, 3, 1], [2, 2, 2, 3, -1], [2, 2, 2, 0, -1]]) {
        for (const fault of ['', 'outer', 'middle', 'inner', 'deep', 'skip', 'visit', 'before', 'cleanup', 'stop', 'done']) {
          assert.deepEqual(observeNested(recovered, limits, fault), observeNested(original, limits, fault),
            `${label} ${limits} ${fault}`);
          comparisons++;
        }
      }
    }
  }
  return comparisons;
}


async function compareNestedExitPrefixes(directory) {
  const prefixes = [
    ['single', 'x.before(i, j);'],
    ['diamond', 'if (x.deep(i, j, 0, 0)) x.before(i, j); else x.visit(i, j); x.cleanup(i, j);'],
  ];
  let comparisons = 0;
  for (const [name, prefix] of prefixes) {
    const source = `export function run(x) {
      outer: for (let i = 0; x.outer(i); i++) {
        if (x.middle(i, 0)) {
          for (let j = 0; ; j++) {
            if (!x.inner(i, j, j)) {
              ${prefix}
              break outer;
            }
            if (x.skip(i, j, 0, 0)) break;
            x.visit(i, j);
          }
        }
        x.cleanup(i);
      }
      return x.done();
    }`;
    const original = (await import(`data:text/javascript,${encodeURIComponent(source)}`)).run;
    const input = join(directory, `exit-prefix-${name}.js`);
    writeFileSync(input, source);
    for (const api of [12, 24]) for (const level of [0, 1, 2]) {
      const label = `exit-prefix-${name}-API${api}-O${level}`;
      const output = join(directory, label);
      const abc = `${output}.abc`;
      execFileSync(compiler, ['--module', '--merge-abc', `--target-api-version=${api}`,
        `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const row = records.find(record => record.source_status !== 2);
      assert.ok(row?.source_complete, `${label} ${JSON.stringify(row?.source_failure)}`);
      const recovered = (await import(pathToFileURL(join(output, row.source)))).run;
      for (const limits of [[0, 2, 2, 1, 0], [2, 0, 2, 1, 0], [2, 1, 2, 1, 0],
        [2, 1, 2, 1, -1], [2, 1, 2, 0, -1]]) {
        for (const fault of ['', 'outer', 'middle', 'inner', 'deep', 'skip', 'visit', 'before', 'cleanup', 'done']) {
          assert.deepEqual(observeNested(recovered, limits, fault), observeNested(original, limits, fault),
            `${label} ${limits} ${fault}`);
          ++comparisons;
        }
      }
    }
  }
  return comparisons;
}

function observeSiblings(fn, [before, middle, after], fault) {
  const events = [];
  const marker = new Error(fault);
  const event = (name, value) => {
    events.push([name, value]);
    assert.ok(events.length < 150);
    if (name === fault) throw marker;
    return value;
  };
  const list = (name, values) => values && new Proxy(values, {
    get(target, key) {
      if (typeof key === 'string') event(name + '.' + key);
      return target[key];
    },
  });
  const input = {
    get first() { return list('first', event('first', before)); },
    get list() { return list('list', event('list', middle)); },
    get last() { return list('last', event('last', after)); },
  };
  try {
    events.push(['return', fn(input, {push(value) { event('log', value); }})]);
  } catch (error) {
    assert.equal(error, marker);
    events.push(['throw', fault]);
  }
  return events;
}

async function compareSiblingContinuations(directory) {
  const before = `const first = input.first;
    if (first && first.length > 0) for (let index = 0; index < first.length; index++) {
      const item = first[index]; if (!item) { log.push("first break"); break; } state = item.value;
    }`;
  const variants = [
    ['counted', 'let state = 2;', `for (let i = 0; i < list.length; ++i) {
      const a = list[i]; if (!a) { log.push("break"); break; } state = a.value; log.push(state);
    }`],
    ['while', 'let state;', `let i = 0; while (i < list.length) {
      const a = list[i++]; if (!a) { log.push("break"); break; } state = a.value; log.push(state);
    }`],
    ['do', 'let state = 2; ' + before, `let i = 0; do {
      const a = list[i++]; if (!a) { log.push("break"); break; } state = a.value; log.push(state);
    } while (i < list.length);`],
    ['twoBreaks', 'let state;', `for (let i = 0; i < list.length; ++i) {
      const a = list[i]; if (!a) { state = -1; log.push("break"); break; }
      if (a.skip) { state = -2; log.push("skip"); break; } state = a.value; log.push(state);
    }`],
  ];
  const values = [null, [], [{value: 8}], [{value: 0}, null], [{skip: true}, {value: 1}]];
  let comparisons = 0;
  for (const [name, prefix, body] of variants) {
    const text = `export function run(input, log) {
      ${prefix}
      let list = input.list;
      if (list && list.length > 0) { ${body} }
      for (let j = 0; j < input.last.length; ++j) { log.push([state, input.last[j]]); }
      return state;
    }`;
    const original = (await import(`data:text/javascript,${encodeURIComponent(text)}`)).run;
    const input = join(directory, `sibling-${name}.js`);
    writeFileSync(input, text);
    for (const api of [18, 24]) for (const level of [0, 1, 2]) {
      const label = `${name}-sibling-API${api}-O${level}`;
      const output = join(directory, label);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', `--target-api-version=${api}`,
        `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const row = records.find(record => record.source_status !== 2);
      assert.ok(row?.source_complete, `${label} ${JSON.stringify(row?.source_failure)}`);
      const recovered = (await import(pathToFileURL(join(output, row.source)))).run;
      for (const first of values) for (const middle of values) for (const after of [[], [0, 1]]) {
        const input = [first, middle, after];
        for (const fault of ['', 'first', 'list.length', 'list.0', 'list.1', 'last', 'last.0', 'log']) {
          assert.deepEqual(observeSiblings(recovered, input, fault), observeSiblings(original, input, fault),
            `${label} ${JSON.stringify(input)} ${fault}`);
          ++comparisons;
        }
      }
    }
  }
  return comparisons;
}

function observeIteratorEntry(run, {limit, ready, stop, items, fault}) {
  const events = [];
  const marker = new Error(fault);
  const note = (name, ...args) => {
    events.push([name, ...args]);
    assert.ok(events.length < 100);
    if (name === fault) throw marker;
  };
  const iterator = {
    get next() {
      note('next:get');
      let index = 0;
      return function () {
        assert.equal(this, iterator);
        note('next', index);
        return index < items.length ? {value: items[index++], done: false} : {done: true};
      };
    },
    get return() {
      note('return:get');
      return function () {
        assert.equal(this, iterator);
        note('close');
        return {};
      };
    },
  };
  const iterable = {
    get [Symbol.iterator]() {
      note('iterator:get');
      return function () {
        assert.equal(this, iterable);
        note('acquire');
        return iterator;
      };
    },
  };
  const work = index => { note('work', index); return index === stop ? null : {ready: index === ready}; };
  const acquire = () => { note('select'); return iterable; };
  const use = value => { note('use', value); return value === 2; };
  const finish = index => { note('finish', index); return index + 10; };
  try {
    events.push(['result', run(limit, work, acquire, use, finish)]);
  } catch (error) {
    assert.equal(error, marker);
    events.push(['throw', fault]);
  }
  return events;
}

async function compareIteratorEntries(directory) {
  const variants = [
    ['break', 'for (const item of acquire(value)) if (use(item)) break;', 'return i;'],
    ['exhaust', 'const items = acquire(value); for (const item of items) use(item);', 'return i;'],
    ['nested', 'for (const item of acquire(value)) use(item);', '++i; continue;'],
  ];
  let comparisons = 0;
  for (const [name, loop, after] of variants) {
    const text = `export function run(limit, work, acquire, use, finish) {
      let i = 0;
      while (i < limit) {
        const value = work(i);
        if (!value) return finish(i);
        if (value.ready) { ${loop} ${after} }
        ++i;
      }
      if (i > 0) use(i);
      return finish(i);
    }`;
    const original = (await import(`data:text/javascript,${encodeURIComponent(text)}`)).run;
    const input = join(directory, `iterator-entry-${name}.js`);
    writeFileSync(input, text);
    for (const api of [18, 24]) for (const level of [0, 1, 2]) {
      const label = `iterator-entry-${name}-API${api}-O${level}`;
      const output = join(directory, label);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', `--target-api-version=${api}`,
        `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      assert.equal(record?.source_complete, true, `${label} ${JSON.stringify(record?.source_failure)}`);
      const actual = (await import(pathToFileURL(join(output, record.source)))).run;
      for (const [limit, ready, stop] of [[0, 0, -1], [3, -1, -1], [3, 1, 0], [3, 0, -1], [3, 1, -1]]) {
        for (const items of [[], [1, 3], [1, 2, 3]]) for (const fault of [
          '', 'work', 'select', 'iterator:get', 'acquire', 'next:get', 'next', 'use', 'return:get', 'close', 'finish',
        ]) {
          const config = {limit, ready, stop, items, fault};
          assert.deepEqual(observeIteratorEntry(actual, config), observeIteratorEntry(original, config),
            `${label} ${JSON.stringify(config)}`);
          ++comparisons;
        }
      }
    }
  }
  return comparisons;
}

async function compareExhaustionLeavingOuterLoop(directory) {
  const selectItems = {
    plain: 'const items = select(value);',
    rethrow: 'let items; try { items = select(value); } catch (error) { throw error; }',
  };
  const adapt = run => (limit, work, select, use, finish) => {
    const input = new Proxy({length: limit}, {get(target, key) {
      if (key === 'length') return target.length;
      const sample = work(Number(key));
      return sample === null ? null : sample.ready;
    }});
    return run(input, select, (result, item) => {
      use(item);
      result.push(item);
    }, result => {
      finish(result.length);
      return result;
    });
  };
  let comparisons = 0;
  for (const [name, acquisition] of Object.entries(selectItems)) {
    const text = `export function run(input, select, use, finish) {
      const result = [];
      for (let i = 0; i < input.length; i++) {
        const value = input[i];
        if (value === null) return result;
        if (value) {
          ${acquisition}
          for (const item of items) { use(result, item); }
          break;
        }
      }
      return finish(result);
    }`;
    const original = (await import(`data:text/javascript,${encodeURIComponent(text)}`)).run;
    const input = join(directory, `exhaustion-leaves-outer-${name}.js`);
    writeFileSync(input, text);
    for (const level of [0, 1, 2]) {
      const label = `exhaustion-leaves-outer-${name}-O${level}`;
      const output = join(directory, label);
      const abc = `${output}.abc`;
      execFileSync(compiler, ['--module', '--merge-abc', '--target-api-version=24',
        `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      assert.equal(record?.source_complete, true, `${label} ${JSON.stringify(record?.source_failure)}`);
      const actual = (await import(pathToFileURL(join(output, record.source)))).run;
      for (const [limit, ready, stop] of [[0, 0, -1], [3, -1, -1], [3, 1, 0], [3, 0, -1], [3, 1, -1]]) {
        for (const items of [[], [1, 3]]) for (const fault of [
          '', 'work', 'select', 'iterator:get', 'acquire', 'next:get', 'next', 'use', 'return:get', 'close', 'finish',
        ]) {
          const config = {limit, ready, stop, items, fault};
          assert.deepEqual(observeIteratorEntry(adapt(actual), config), observeIteratorEntry(adapt(original), config),
            `${label} ${JSON.stringify(config)}`);
          ++comparisons;
        }
      }
    }
  }
  assert.equal(comparisons, 660);
  return comparisons;
}

function observeProtectedExits(run, limit, exit, stop, fault) {
  const error = new Error('protected exit');
  const log = [];
  const counts = new Map();
  const record = (name, thrown) => {
    assert.ok(log.length < 50);
    if (thrown !== undefined) assert.equal(thrown, error);
    log.push([name, thrown === error]);
    const calls = (counts.get(name) ?? 0) + 1;
    counts.set(name, calls);
    if (fault === name) throw error;
    return calls;
  };
  const f = {
    head: () => record('head') <= limit,
    exit: () => record('exit') === exit,
    stop: () => record('stop') === stop,
    body: () => record('body'),
    after: () => record('after'),
    middle: () => record('middle'),
    caught: thrown => record('caught', thrown),
    handle: thrown => record('handle', thrown),
    cleanup: () => record('cleanup'),
    finish: () => record('finish'),
  };
  try {
    return {log, value: run(Object.fromEntries(Array.from({length: limit}, (_, i) => [i, i])), f)};
  } catch (thrown) {
    assert.equal(thrown, error);
    return {log, thrown: true};
  }
}

async function compareProtectedExits(directory) {
  const inner = {
    both: 'try { if(f.exit()) break outer; if(f.stop()) break middle; f.body(); } catch(e) { f.caught(e); }',
    split: 'try { if(f.exit()) break outer; f.body(); } catch(e) { f.caught(e); } if(f.stop()) break middle;',
    finalizer: 'try { if(f.exit()) break outer; if(f.stop()) break middle; f.body(); } finally { f.cleanup(); }',
  };
  let comparisons = 0;
  for (const [kind, loop] of [['while', 'while (f.head())'], ['enumeration', 'for (const key in items)']]) {
    for (const [name, body] of Object.entries(inner)) {
      const source = `export function run(items, f) {
        outer: { middle: {
          try { ${loop} { ${body} } f.after(); } catch(e) { f.handle(e); }
        } f.middle(); }
        return f.finish();
      }`;
      const original = (await import(`data:text/javascript,${encodeURIComponent(source)}`)).run;
      const input = join(directory, `protected-exit-${kind}-${name}.js`);
      writeFileSync(input, source);
      for (const level of [0, 1, 2]) {
        const label = `protected-exit-${kind}-${name}-O${level}`;
        const output = join(directory, label);
        const abc = `${output}.abc`;
        execFileSync(compiler, ['--module', '--merge-abc', '--target-api-version=18',
          `--opt-level=${level}`, `--output=${abc}`, input]);
        execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
        const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
        const row = records.find(record => record.source_status !== 2);
        assert.equal(row?.source_complete, true, `${label} ${JSON.stringify(row?.source_failure)}`);
        const recovered = (await import(pathToFileURL(join(output, row.source)))).run;
        for (const [limit, exit, stop] of [[0, 0, 0], [3, 0, 0], [3, 2, 0], [3, 0, 2]]) {
          for (const fault of ['', 'head', 'exit', 'stop', 'body', 'cleanup', 'after', 'middle', 'finish']) {
            assert.deepEqual(observeProtectedExits(recovered, limit, exit, stop, fault),
              observeProtectedExits(original, limit, exit, stop, fault), `${label} ${limit} ${exit} ${stop} ${fault}`);
            ++comparisons;
          }
        }
      }
    }
  }
  return comparisons;
}

function observeProtectedDestructuring(run, [limit, stop, skip, length], fault, failClose, request) {
  const log = [];
  const thrown = new Error(fault);
  const closeError = new Error('close');
  const payload = new Error('resume payload');
  const values = new Map();
  const note = (site, ...items) => {
    log.push([site, ...items]);
    assert.ok(log.length < 240);
    if (site === fault) throw thrown;
  };
  const iterable = (kind, items) => ({[Symbol.iterator]() {
    note(kind + ':acquire');
    let index = 0;
    const iterator = {
      get next() {
        note(kind + ':get next');
        return function() {
          assert.equal(this, iterator);
          const at = index++;
          note(kind + ':next', at);
          return {
            get done() { note(kind + ':done', at); return at >= items.length; },
            get value() { note(kind + ':value', at); return items[at]; },
          };
        };
      },
      get return() {
        note(kind + ':get return');
        return function() {
          assert.equal(this, iterator);
          note(kind + ':return');
          if (failClose) throw closeError;
          return {};
        };
      },
    };
    return iterator;
  }});
  const classify = error => {
    assert.ok(error === thrown || error === closeError || error === payload);
    if (error === payload) return 'resume payload';
    return error === thrown ? 'failure' : 'close failure';
  };
  let left = 0;
  try {
    const result = run({
      more(i) { note('more', i); return i < limit; },
      get right() { note('right'); return iterable('pattern', [5, 8, 13].slice(0, length)); },
      get left() {
        note('left');
        return iterable('loop', Array.from({length}, (_, i) => {
          const value = iterable('pattern', [++left, i, length]);
          values.set(value, left);
          return value;
        }));
      },
      stop(value) { note('stop', value); return stop; },
      skip(value) { note('skip', value); return skip; },
      observe(...values) { note('observe', ...values.map(x => typeof x === 'object' ? 'object' : x)); },
      failed(error) { note('failed', classify(error)); },
      rest(i) { note('rest', i); },
      mark(i) { note('mark', i); },
      read() { note('read'); return 2; },
    });
    if (!request) return [result, log];
    const save = ({value, done}) => {
      if (value !== null && typeof value === 'object' && value !== payload) assert.ok(values.has(value));
      note('generator:result', value === payload ? classify(value) : (values.get(value) ?? value), done);
    };
    save(result.next());
    save(result[request](payload));
    save(result.next());
    return [undefined, log];
  } catch (error) { return [classify(error), log]; }
}

async function compareProtectedDestructuring(directory) {
  const variants = {
    block: `outer: for (let i=0;o.more(i);i++) { inner: {
      try { const [a,b]=o.right; if(o.stop(a)) break outer; if(o.skip(b)) break inner;
        for (const x of o.left) o.observe(x); } catch(e) { o.failed(e); }
      o.rest(i); } o.mark(i); } return o.read();`,
    loop: `outer: for (let i=0;o.more(i);i++) {
      try { const [a,b]=o.right; if(o.stop(a)) break outer; if(o.skip(b)) continue outer;
        for (const x of o.left) o.observe(x); } catch(e) { o.failed(e); }
      o.mark(i); } return o.read();`,
    nested: `for (const x of o.left) { const [a,b]=x; o.observe(a,b); } return o.read();`,
    generator: `for (const x of o.left) yield x; return o.read();`,
    generatorCaught: `try { for (const x of o.left) yield x; return o.read(); } catch(e) { return o.failed(e); }`,
  };
  let comparisons = 0;
  for (const [name, body] of Object.entries(variants)) {
    const requests = name.startsWith('generator') ? ['next', 'return', 'throw'] : [undefined];
    const source = `export function${requests[0] ? '*' : ''} run(o) { ${body} }`;
    const original = (await import(`data:text/javascript,${encodeURIComponent(source)}`)).run;
    const input = join(directory, `destructuring-${name}.js`);
    writeFileSync(input, source);
    for (const api of [18, 24]) for (const level of [0, 1, 2]) {
      const label = `destructuring-${name}-API${api}-O${level}`;
      const output = join(directory, label);
      const abc = `${output}.abc`;
      execFileSync(compiler, ['--module', '--merge-abc', `--target-api-version=${api}`,
        `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const row = records.find(record => record.source_status !== 2);
      assert.equal(row?.source_complete, true, `${label} ${JSON.stringify(row?.source_failure)}`);
      const recovered = (await import(pathToFileURL(join(output, row.source)))).run;
      for (const config of [[0, false, false, 3], [2, false, false, 0], [2, false, false, 3],
        [2, true, false, 3], [2, false, true, 3]]) for (const request of requests) {
        const [, log] = observeProtectedDestructuring(original, config, '', false, request);
        const sites = log.map(([site]) => site).filter(site => site !== 'failed' && site !== 'generator:result');
        for (const fault of ['', ...new Set(sites)]) {
          for (const failClose of [false, true]) {
            assert.deepEqual(observeProtectedDestructuring(recovered, config, fault, failClose, request),
              observeProtectedDestructuring(original, config, fault, failClose, request), `${label} ${config} ${fault} ${failClose} ${request}`);
            ++comparisons;
          }
        }
      }
    }
  }
  return comparisons;
}

function observeGeneratorClose(run, request, failures) {
  const events = [];
  const payload = new Error('caller payload');
  const classify = error => error === payload ? 'caller payload' : error;
  const markers = {outer: new Error('outer'), middle: new Error('middle'), inner: new Error('inner')};
  const exception = error => {
    for (const [name, marker] of Object.entries(markers)) if (error === marker) return name;
    assert.ok(error === payload || error instanceof TypeError);
    return error === payload ? classify(error) : 'TypeError';
  };
  const iterable = name => ({[Symbol.iterator]() {
    events.push([name, 'acquire']);
    let done = false;
    return {
      next() {
        events.push([name, 'next']);
        const result = {done, value: name};
        done = true;
        return result;
      },
      get return() {
        events.push([name, 'read return']);
        const mode = failures[name];
        if (mode === 'getter') throw markers[name];
        if (mode === 'missing') return undefined;
        if (mode === 'null') return null;
        const iterator = this;
        return function(...args) {
          assert.equal(this, iterator);
          assert.deepEqual(args, []);
          events.push([name, 'call return']);
          if (mode === 'call') throw markers[name];
          return mode === 'primitive' ? 7 : {};
        };
      },
    };
  }});
  const generator = run({
    outer: iterable('outer'),
    middle(value) {
      events.push(['select middle', value]);
      return iterable('middle');
    },
    inner(value) {
      events.push(['select inner', value]);
      return iterable('inner');
    },
    caught(error) { events.push(['caught', exception(error)]); return 'caught'; },
  });
  const step = mode => {
    try {
      const {value, done} = generator[mode](payload);
      events.push([mode, classify(value), done]);
    } catch (error) {
      events.push([mode, 'throw', exception(error)]);
    }
  };
  step('next');
  step(request);
  step('next');
  return events;
}

async function compareGeneratorCloseChains(directory) {
  const nested = 'for (const x of o.outer) for (const y of o.inner(x)) yield y;';
  const variants = {
    single: 'for (const x of o.outer) yield x;',
    nested,
    caught: `try { ${nested} } catch (error) { return o.caught(error); }`,
    deeper: 'for (const x of o.outer) for (const y of o.middle(x)) for (const z of o.inner(y)) yield z;',
  };
  const modes = ['object', 'missing', 'null', 'getter', 'call', 'primitive'];
  let comparisons = 0;
  for (const [name, body] of Object.entries(variants)) {
    const source = `export function* run(o) { ${body} }`;
    const original = (await import(`data:text/javascript,${encodeURIComponent(source)}`)).run;
    const input = join(directory, `generator-close-${name}.js`);
    writeFileSync(input, source);
    for (const api of [18, 24]) for (const level of [0, 1, 2]) {
      const label = `generator-close-${name}-API${api}-O${level}`;
      const output = join(directory, label);
      const abc = `${output}.abc`;
      execFileSync(compiler, ['--module', '--merge-abc', `--target-api-version=${api}`,
        `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const row = records.find(record => record.source_status !== 2);
      assert.equal(row?.source_complete, true, `${label} ${JSON.stringify(row?.source_failure)}`);
      const emitted = join(output, row.source);
      execFileSync(compiler, ['--module', '--merge-abc', `--target-api-version=${api}`,
        `--opt-level=${level}`, `--output=${output}-recompiled.abc`, emitted]);
      const recovered = (await import(pathToFileURL(emitted))).run;
      for (const request of ['next', 'return', 'throw']) {
        for (const outer of modes) for (const inner of name === 'single' ? ['object'] : modes) {
          const failures = {outer, middle: outer, inner};
          assert.deepEqual(observeGeneratorClose(recovered, request, failures),
            observeGeneratorClose(original, request, failures), `${label} ${request} ${outer} ${inner}`);
          ++comparisons;
        }
      }
    }
  }
  return comparisons;
}

function observeNestedIteratorReturn(run, values, select, modes, fault) {
  const events = [];
  const sentinel = new Error('sentinel');
  const payload = {};
  const identify = value => value === sentinel ? 'sentinel' : value === payload ? 'payload' :
    value instanceof TypeError ? 'TypeError' : value;
  const note = (site, value) => {
    events.push([site, value]);
    if (site === fault) throw sentinel;
  };
  const iterable = (name, items, mode) => ({[Symbol.iterator]() {
    note(`${name}:acquire`);
    let index = 0;
    return {
      next() {
        note(`${name}:next`, index);
        return index < items.length ? {value: items[index++]} : {done: true};
      },
      get return() {
        note(`${name}:read return`);
        if (mode === 'missing') return undefined;
        if (mode === 'null') return null;
        if (mode === 'noncallable') return 1;
        const iterator = this;
        return function (...args) {
          assert.equal(this, iterator);
          assert.deepEqual(args, []);
          note(`${name}:call return`);
          return mode === 'primitive' ? 1 : {};
        };
      },
    };
  }});
  const rows = values.map((items, i) => iterable(`row${i}`, items, modes[1]));
  const hooks = {
    read(value) { note('read', value); return payload; },
    note(value) {
      const row = rows.indexOf(value);
      note('note', row === -1 ? identify(value) : `row${row}`);
      return payload;
    },
  };
  try {
    events.push(['result', identify(run(iterable('outer', rows, modes[0]), select, hooks))]);
  } catch (error) {
    assert.ok(error === sentinel || error instanceof TypeError);
    events.push(['throw', identify(error)]);
  }
  return events;
}

async function compareNestedIteratorReturns(directory) {
  const selection = 'for (const row of input) for (const item of row)';
  const variants = {
    simple: `${selection} if (item > select) return item;`,
    following: `for (const row of input) {
      for (const item of row) { if (item > select) return item; hooks.note(item); }
      hooks.note(row);
    }`,
    caught: `try { ${selection} if (item > select) return hooks.read(item); }
      catch (error) { return hooks.note(error); }`,
    twoReturns: `${selection} {
      if (item > select) return item;
      if (item < select) return hooks.read(item);
    }`,
  };
  const closing = [
    [['object', 'object'], ''], [['object', 'missing'], ''], [['null', 'object'], ''],
    [['primitive', 'object'], ''], [['object', 'primitive'], ''],
    [['object', 'noncallable'], ''], [['object', 'object'], 'outer:read return'],
    [['object', 'object'], 'row1:read return'], [['object', 'object'], 'outer:call return'],
    [['object', 'object'], 'row1:call return'], [['primitive', 'primitive'], 'row1:call return'],
    [['object', 'object'], 'row1:acquire'], [['object', 'object'], 'row1:next'],
    [['object', 'object'], 'read'], [['object', 'object'], 'note'],
  ];
  let comparisons = 0;
  for (const [name, body] of Object.entries(variants)) for (const concurrent of [false, true]) {
    const source = `export function run(input, select, hooks) {
      ${concurrent ? '"use concurrent";' : ''}
      ${body}
      return -1;
    }`;
    const original = (await import(`data:text/javascript,${encodeURIComponent(source)}`)).run;
    const input = join(directory, `nested-return-${name}-${concurrent}.js`);
    writeFileSync(input, source);
    for (const api of [18, 24]) for (const level of [0, 1, 2]) {
      const label = `nested-return-${name}-${concurrent}-API${api}-O${level}`;
      const output = join(directory, label);
      const abc = `${output}.abc`;
      const compilerOptions = ['--module', '--merge-abc', `--target-api-version=${api}`, `--opt-level=${level}`];
      execFileSync(compiler, [...compilerOptions, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const row = records.find(record => record.source_status !== 2);
      assert.equal(row?.source_complete, true, `${label} ${JSON.stringify(row?.source_failure)}`);
      const emitted = join(output, row.source);
      assert.equal(readFileSync(emitted, 'utf8').includes('"use concurrent";'), concurrent);
      execFileSync(compiler, [...compilerOptions, `--output=${output}-recompiled.abc`, emitted]);
      const recovered = (await import(pathToFileURL(emitted))).run;
      for (const values of [[], [[2], [2], []], [[2], [3, 1], [4]], [[2], [1, 3], [4]]]) {
        for (const [modes, fault] of closing) {
          assert.deepEqual(observeNestedIteratorReturn(recovered, values, 2, modes, fault),
            observeNestedIteratorReturn(original, values, 2, modes, fault),
            `${label} ${JSON.stringify(values)} ${modes} ${fault}`);
          ++comparisons;
        }
      }
    }
  }
  return comparisons;
}

const directory = mkdtempSync(join(tmpdir(), 'abcd-loop-exit-nesting-'));
try {
  const source = join(directory, 'oracle.mjs');
  copyFileSync(fixture, source);
  const oracle = await import(pathToFileURL(source));
  let comparisons = await compareExhaustionLeavingOuterLoop(directory);
  comparisons += await compareIteratorEntries(directory);
  comparisons += await compareNestedTerminals(directory);
  comparisons += await compareNestedExitPrefixes(directory);
  comparisons += await compareSiblingContinuations(directory);
  const protectedComparisons = await compareProtectedExits(directory);
  const destructuringComparisons = await compareProtectedDestructuring(directory);
  const generatorComparisons = await compareGeneratorCloseChains(directory);
  const nestedReturnComparisons = await compareNestedIteratorReturns(directory);
  for (const level of [0, 1, 2]) {
    const abc = join(directory, `O${level}.abc`);
    const output = join(directory, `O${level}`);
    execFileSync(compiler, ['--module', '--merge-abc', `--opt-level=${level}`, '--output', abc, fixture]);
    execFileSync(engine, [abc, output, '--value-source', '--debug-artifacts']);
    const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
    const [record] = records.filter(row => row.source_status !== 2);
    assert.equal(record?.source_complete, true, JSON.stringify(record));
    const actual = await import(pathToFileURL(join(output, record.source)));
    for (const name of Object.keys(oracle)) for (const allowance of limits) for (const failure of failureSites) {
      assert.deepEqual(await observe(actual[name], allowance, failure), await observe(oracle[name], allowance, failure),
        `O${level} ${name} ${JSON.stringify(allowance)} ${failure}`);
      ++comparisons;
    }
  }
  console.log(`${comparisons} loop nesting trace comparisons`);
  console.log(`${protectedComparisons} protected loop exit trace comparisons`);
  console.log(`${destructuringComparisons} protected destructuring and iteration trace comparisons`);
  console.log(`${generatorComparisons} generator iterator close trace comparisons`);
  console.log(`${nestedReturnComparisons} nested iterator return trace comparisons`);
} finally {
  rmSync(directory, {recursive: true, force: true});
}
