// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0
import assert from 'node:assert/strict';
import {checkGeneratedPositions} from './source_header.mjs';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {dirname, join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, compiler] = process.argv.slice(2);
const root = mkdtempSync(join(process.cwd(), 'debug-recovery-'));
const program = `export function compute(price, count) {
  const subtotal = price * count;
  const tax = subtotal + 3;
  return [subtotal, tax, price];
}
export function split(price, qty) {
  let sum;
  if (price) sum = price + 1; else sum = qty + 2;
  return [sum, sum];
}
export function captured(initial) {
  return function update(step) { initial += step; return initial; };
}
export function noarg() {
  const stamp = Math.max(4, 9);
  return [stamp, stamp];
}
export function shadow(first) {
  const value2 = first + 1;
  const value3 = value2 + 2;
  return [value2, value3, first];
}`;
function compile(name, code, debug, options = []) {
  const abc = name + '.abc';
  const output = join(root, name);
  writeFileSync(join(root, name + '.js'), code);
  execFileSync(compiler, ['--module', ...options, ...(debug ? ['--debug-info'] : []),
    '--output=' + abc, name + '.js'], {cwd: root});
  execFileSync(engine, ['d', abc, '-o', output, '--workers', '8', '--debug-artifacts'],
    {cwd: root, env: {...process.env, ABCD_CACHE_DIR: 'off'}});
  const read = file => JSON.parse(readFileSync(join(output, file), 'utf8'));
  const row = read('manifest.json').records.find(row => row.source || row.approximate_source);
  assert.ok(row);
  const file = join(output, row.source || row.approximate_source);
  return {file, text: readFileSync(file, 'utf8'), row, read};
}
try {
  for (const debug of [true, false]) {
    const {file, text, row, read} = compile(debug ? 'named' : 'stripped', program, debug);
    const mod = await import(pathToFileURL(file).href);
    assert.deepEqual(mod.compute(4, 5), [20, 23, 4]);
    assert.deepEqual(mod.split(0, 7), [9, 9]);
    assert.deepEqual(mod.split(3, 7), [4, 4]);
    const update = mod.captured(7);
    assert.deepEqual([update(2), update(4)], [9, 13]);
    assert.deepEqual(mod.noarg(), [9, 9]);
    assert.deepEqual(mod.shadow(5), [6, 8, 5]);
    if (!debug) {
      assert.doesNotMatch(text, /\b(subtotal|tax|stamp)\b/);
      continue;
    }
    for (const word of ['price','count','subtotal','tax','sum','stamp'])
      assert.ok(text.includes(word), text);
    assert.match(text, /let initialCaptured\d+ = initial;/);
    const methods = read(row.metadata).methods;
    const compute = methods.find(m => m.runtime_name === 'compute');
    assert.deepEqual(compute.debug.formals.map(f => f.name), ['price', 'count']);
    assert.ok(compute.debug.formals.every(f => f.type === 'any' && f.signature === 'any'));
    assert.ok(methods.some(m => m.annotations.some(a => a.descriptor && a.elements &&
      a.members.length === a.elements && a.members.every(e => e.name && Number.isInteger(e.bits)))));
    const spans = read(row.method_positions).positions.filter(s => s.method === compute.entity);
    assert.ok(spans.some(s => s.original?.line === 1 && s.original.column > 0));
    checkGeneratedPositions(text, spans);
    for (const span of spans) {
      const event = compute.debug.scopes.positions.filter(p => p.pc <= span.pc).at(-1);
      if (event?.line == null) assert.equal(span.original, undefined);
      else assert.deepEqual([span.original.method, span.original.line, span.original.column],
        [compute.entity, event.line, event.column]);
    }
  }
  // A previous member argument may require expanded selection discovery.
  // The later callee must still be read lazily, before its own argument.
  for (const [name, first] of [
    ['nestedSave', 'v == null ? null : g(h(v) ? v : j())'],
    ['sharedSave', 'v ? g(v ? j() : v) : v'],
    ['plainSave', 'v'],
  ]) {
    const code = `export function make(f, g, h, j) {
      return function(a, v) {
        try {
          a.send(${first});
          a.x = v == null ? null : f(g(h(v) ? v : j()));
          return a.x;
        } catch (e) { return e; }
      };
    }`;
    const {file, row} = compile(name, code, true, ['--merge-abc', '--record-name=' + name]);
    assert.equal(row.source_status, 0);
    const reference = await import('data:text/javascript,' + encodeURIComponent(code));
    const restored = await import(pathToFileURL(file));
    function invoke(make, value, stop) {
      const events = [];
      const step = name => x => {
        events.push([name, x]);
        if (events.length === stop) throw name;
        return x;
      };
      const run = make(step('outer'), step('inner'), step('test'), step('fallback'));
      return [run({send: step('send')}, value), events];
    }
    for (const value of [null, 0, 5]) for (let stop = 0; stop <= 8; ++stop)
      assert.deepEqual(invoke(restored.make, value, stop), invoke(reference.make, value, stop));
  }
  // Rethrowing through a retained Catch can revisit an outer close with
  // different inner iterators already closed. Preserve the saved value.
  for (const [name, transfer, handler] of [
    ['relayBreak', 'break', 'throw e'],
    ['relayThrow', 'throw y', 'throw e'],
    ['observedBreak', 'break', 'p(e); throw e'],
  ]) {
    const code = `export function run(a,p) {
      let s = 0;
      try {
        for (const x of a) {
          try { for (const y of x) { s = p(y); if (p(y)) ${transfer}; } }
          catch (e) { ${handler}; }
        }
      } catch (e) { p(s); return s; }
      return s;
    }`;
    const {file, row} = compile(name, code, false, ['--merge-abc', '--record-name=' + name]);
    assert.equal(row.source_status, 0);
    const reference = await import('data:text/javascript,' + encodeURIComponent(code));
    const restored = await import(pathToFileURL(file));
    function invoke(run, failure) {
      const events = [];
      function* items(label, value) {
        try { yield value; }
        finally {
          events.push(label);
          if (failure === label) throw label;
        }
      }
      const result = run(items('outer', items('inner', 4)), value => {
        events.push(value);
        if (failure === events.length) throw 'call';
        return value + 1;
      });
      return {result, events};
    }
    for (const failure of [null, 1, 2, 'inner', 'outer'])
      assert.deepEqual(invoke(restored.run, failure), invoke(reference.run, failure));
  }
  // The captured constructor survives reassignment of the exported binding.
  // Exercise both an initializer and a direct declaration, including a
  // descendant closure and names already taken by a field and module binding.
  for (const [name, fields, opt] of [
    ['plain', '', 0],
    ['initialized', 'static current;', 0],
    ['optimized', 'static current;', 2],
    ['collision', 'static RegistryRef = 11; static current;', 2],
  ]) {
    const conflict = name === 'collision';
    const {file, text} = compile(name, `
      ${conflict ? 'export const RegistryClass = 9;' : ''}
      export class Registry {
        ${fields}
        static open() {
          if (!Registry.current) Registry.current = new Registry();
          return Registry.current;
        }
        read() { return () => Registry.current; }
      }
      export function reset() { Registry = null; }
    `, false, [`--opt-level=${opt}`]);
    const mod = await import(pathToFileURL(file).href);
    const original = mod.Registry;
    const item = original.open();
    const read = item.read();
    mod.reset();
    assert.equal(mod.Registry, null);
    assert.equal(original.open(), item);
    assert.equal(read(), item);
    assert.equal(original.name, 'Registry');
    assert.match(text, /new RegistryRef\d*\(\)/);
    assert.doesNotMatch(text, /(?:local|value)\d+\.current/);
    if (conflict) {
      assert.equal(mod.RegistryClass, 9);
      assert.equal(original.RegistryRef, 11);
      assert.match(text, /new RegistryRef\d+\(\)/);
      assert.match(text, /const RegistryClass\d+ = class Registry/);
    }
  }
  // A mutable captured binding is not a stable reference to the class.
  {
    const {file, text} = compile('writable', `
      export function make() {
        let active = class Worker {};
        return [() => active, next => { active = next; }];
      }
    `, false);
    const [read, write] = (await import(pathToFileURL(file).href)).make();
    assert.equal(read().name, 'Worker');
    write(null);
    assert.equal(read(), null);
    assert.doesNotMatch(text, /\bWorkerRef\d*\b/);
  }
  // Debug locals can preserve a separate incoming edge for a negation
  // even when the enclosing simultaneous test and keep is not fused.
  for (const [name, tail] of [
    ['guards', '&& v.x !== "" && v.y !== ""'],
    ['reversed', '&& "" !== v.y && "" !== v.x'],
    ['operand', '&& v.x'],
  ]) {
    const code = `import {checks, audit} from "./hooks.mjs";
      export function choose(v) {
        const keep = !checks.reject(v.x) && !checks.reject(v.y) ${tail};
        audit.record("[" + (keep ? "yes" : "no") + "]");
        return keep;
      }`;
    const {file, row} = compile(name, code, true, ['--merge-abc', '--record-name=' + name]);
    assert.ok(row.source, name + JSON.stringify(row.source_failure));
    const hooks = join(dirname(file), 'hooks.mjs');
    writeFileSync(hooks, 'export const checks = {}, audit = {};');
    const bindings = await import(pathToFileURL(hooks));
    const restored = await import(pathToFileURL(file));
    const original = join(dirname(file), 'original.mjs');
    writeFileSync(original, code);
    const reference = await import(pathToFileURL(original));
    function run(fn, x, y, stop) {
      const events = [];
      function observe(event, result) {
        events.push(event);
        if (events.length === stop) throw events;
        return result;
      }
      bindings.checks.reject = value => observe(['check', value], value === null);
      bindings.audit.record = message => observe(message);
      try {
        const result = fn({get x() { return observe('x', x); }, get y() { return observe('y', y); }});
        return {events, result};
      } catch (error) {
        assert.equal(error, events);
        return {events, threw:true};
      }
    }
    for (const x of [null, "", 0, "a"]) for (const y of [null, "", "b"]) {
      for (let stop = 0; stop <= 7; ++stop)
        assert.deepEqual(run(restored.choose, x, y, stop), run(reference.choose, x, y, stop));
    }
  }
  // Reading the second method precedes evaluation of its object argument.
  // Replacing it from a getter must not change which function runs.
  for (const [name, body] of [
    ['chain', 'return {result: a.open(v.z ? 1 : 2).take({b:v.x ? 1 : 2})};'],
    ['fallback', 'return v.ready ?? {result: a.open(v.z ?? 2).take({b:(v.x ?? 1) + 2})};'],
    ['saved', 'const arg = {b:v.x ? 1 : 2}; return {result: a.open(v.z ? 1 : 2).take(arg)};'],
  ]) {
    const code = `export function run(a, v) { ${body} }`;
    const {file, row} = compile(name, code, true, ['--merge-abc', '--record-name=' + name]);
    assert.equal(row.source_status, 0);
    const reference = await import('data:text/javascript,' + encodeURIComponent(code));
    const restored = await import(pathToFileURL(file));
    function invoke(fn, value, stop) {
      const events = [];
      function note(event, result) {
        events.push(event);
        if (events.length === stop) throw events;
        return result;
      }
      const target = {
        get take() {
          return note('lookup', function(arg) {
            assert.equal(this, target);
            return note('original', arg);
          });
        },
      };
      const a = {open(key) { assert.equal(this, a); return note(['open', key], target); }};
      const v = {
        get ready() { return note('ready', value === 0 ? 0 : null); },
        get z() { return note('z', value); },
        get x() {
          Object.defineProperty(target, 'take', {value(arg) { return note('replacement', arg); }});
          return note('x', value);
        },
      };
      try {
        return {result:fn(a, v), events};
      } catch (error) {
        assert.equal(error, events);
        return {threw:true, events};
      }
    }
    for (const value of [null, 0, 4]) for (let stop = 0; stop <= 6; ++stop)
      assert.deepEqual(invoke(restored.run, value, stop), invoke(reference.run, value, stop));
  }
  // A throwing cleanup replaces the pending exception. The original
  // handler must never catch the same cleanup twice.
  for (const [name, nested, exceptional, normal] of [
    ['cleanupCall', false, 'a.done()', 'a.done()'],
    ['cleanupNested', true, 'a.inner.done(a.key)', 'a.inner.done(a.key)'],
    ['cleanupDifferent', true, 'a.inner.done(a.key)', 'a.done()'],
  ]) {
    const body = `try { a.run(); } catch (e) { ${exceptional}; throw e; }
      ${normal}; return v ? a.y() : a.n();`;
    const code = `export function run(a, v) {
      ${nested ? 'try {' + body + '} catch (e) { return a.fail(e); }' : body}
    }`;
    const {file, row} = compile(name, code, true, ['--merge-abc', '--record-name=' + name]);
    assert.equal(row.source_status, 0);
    const original = await import('data:text/javascript,' + encodeURIComponent(code));
    const restored = await import(pathToFileURL(file));
    function observe(run, value, pending, failure) {
      const events = [];
      function note(event) {
        events.push(event);
        if (failure === event) throw event;
      }
      const a = {
        run() { note('run'); if (pending) throw 'pending'; },
        get inner() { note('inner'); return this; },
        get key() { note('key'); return 9; },
        done(arg) { events.push([this === a, arg]); note('done'); },
        y() { return true; }, n() { return false; },
        fail(e) { events.push('caught'); return e; },
      };
      try { return {result:run(a, value), events}; }
      catch (error) { return {error, events}; }
    }
    for (const value of [false, true]) for (const pending of [false, true])
      for (const failure of [null, 'inner', 'key', 'done'])
        assert.deepEqual(observe(restored.run, value, pending, failure),
          observe(original.run, value, pending, failure));
  }
  // The unrelated final selection also activates expression scope replay.
  // Only the initialized capture can cross the try entry, never a getter.
  for (const [name, base, call] of [
    ['captureEntry', 'obj', 't.f(a)'],
    ['captureChain', 'obj', 't.log.f(a)'],
    ['getterEntry', 'obj.log', 't.f(a)'],
  ]) {
    const code = `export function make(obj, g) {
      return function(a) {
        const t = ${base};
        try { ${call}; } catch (e) { g(e); }
        return a ? g(a) : g(1);
      };
    }`;
    const {file, row} = compile(name, code, true, ['--merge-abc', '--record-name=' + name]);
    assert.equal(row.source_status, 0);
    const original = await import('data:text/javascript,' + encodeURIComponent(code));
    const restored = await import(pathToFileURL(file));
    function observe(make, value, failure) {
      const events = [];
      function note(event) {
        events.push(event);
        if (event === failure) throw event;
      }
      const obj = {
        get log() { note('get'); return this; },
        f(arg) { assert.equal(this, obj); note('call'); events.push(arg); },
      };
      const run = make(obj, arg => { events.push(arg); return arg; });
      try {
        return {events, result:run(value)};
      } catch (error) {
        assert.equal(error, failure);
        return {events, thrown:error};
      }
    }
    for (const value of [0, 7]) for (const failure of [null, 'get', 'call'])
      assert.deepEqual(observe(restored.make, value, failure), observe(original.make, value, failure));
  }
  // A saved reference input runs before method lookup. Get, conversion
  // and Set still run after lookup, and only postfix passes the old number.
  for (const [name, expr] of [
    ['savedBase', 'a.take(b.x--)'],
    ['computedBase', 'a.take(7, b[key]++)'],
    ['prefixBase', 'a.take(++b.x)'],
  ]) {
    const code = `export async function run(a, load, key) {
      const b = await load();
      return ${expr};
    }`;
    const {file, row} = compile(name, code, true, ['--merge-abc', '--record-name=' + name]);
    assert.equal(row.source_status, 0);
    const original = await import('data:text/javascript,' + encodeURIComponent(code));
    const restored = await import(pathToFileURL(file));
    async function observe(run, number, stop) {
      const events = [];
      function note(...event) {
        events.push(event);
        if (events.length === stop) throw events;
      }
      const a = {
        get take() {
          note('lookup');
          return function(...args) { note('call', this === a); return args; };
        },
      };
      const b = {
        get x() {
          note('get');
          return {valueOf() { note('convert'); return number; }};
        },
        set x(value) { note('set', value); },
      };
      try {
        const result = await run(a, () => { note('load'); return b; }, 'x');
        return {events, result};
      } catch (error) {
        assert.equal(error, events);
        return {events, rejected:true};
      }
    }
    for (const number of ['3', 4n]) for (let stop = 0; stop <= 6; ++stop)
      assert.deepEqual(await observe(restored.run, number, stop), await observe(original.run, number, stop));
  }
  // An early object must finish before a later getter changes its inputs.
  // At the final index the object may still be emitted with the array.
  for (const [name, entries] of [
    ['earlyObject', '{x:(a.x || 0) + (a.y || 0)}, {x:a.x ? 1 : 2}, a.z'],
    ['nestedObject', '{x:f((a.x || 0) - (a.y || 0))}, {x:a?.x, k:{z:[]}}, a.z'],
    ['lastObject', '{x:(a.x || 0) + (a.y || 0)}, a.z, {x:a.x ? 1 : 2}'],
  ]) {
    const code = `export function run(a, f) { return [${entries}]; }`;
    const {file, row} = compile(name, code, true, ['--merge-abc', '--record-name=' + name]);
    assert.equal(row.source_status, 0);
    const original = await import('data:text/javascript,' + encodeURIComponent(code));
    const restored = await import(pathToFileURL(file));
    function observe(run, value, stop) {
      const events = [];
      function note(key, result) {
        events.push(key);
        if (events.length === stop) throw events;
        return result;
      }
      const input = {
        get x() { return note('x', value); },
        get y() { return note('y', 3); },
        get z() { value = !value; return note('z', 7); },
      };
      try {
        return {result:run(input, n => note('f', n)), events};
      } catch (error) {
        assert.equal(error, events);
        return {threw:true, events};
      }
    }
    for (const value of [0, 4]) for (let stop = 0; stop <= 5; ++stop)
      assert.deepEqual(observe(restored.run, value, stop), observe(original.run, value, stop));
  }
  // Earlier comparisons must keep the outer receiver and rejection path
  // even when only a later argument proves the member reference.
  for (const [name, body] of [
    ['comparisons', 'return a.take(b?.x === false, b?.y === false);'],
    ['resumed', 'const c = await b; return a.take(c?.x === false, c?.y === false, c?.z === false);'],
    ['priorRead', 'const first = b?.x === false; return a.take(first, b?.y === false);'],
  ]) {
    const code = `export async function run(a, b) { ${body} }`;
    const {file, row} = compile(name, code, true, ['--merge-abc', '--record-name=' + name]);
    assert.equal(row.source_status, 0);
    const original = await import('data:text/javascript,' + encodeURIComponent(code));
    const restored = await import(pathToFileURL(file));
    async function observe(run, missing, stop) {
      const events = [];
      function note(event) {
        events.push(event);
        if (events.length === stop) throw events;
      }
      const a = {
        get take() {
          note('lookup');
          return function(...args) { note('call'); return [this === a, ...args]; };
        },
      };
      const b = {
        get x() {
          note('x');
          Object.defineProperty(a, 'take', {value() { note('replacement'); }});
          return false;
        },
        get y() { note('y'); return 0; },
        get z() { note('z'); return false; },
      };
      try {
        return {result:await run(a, missing ? null : b), events};
      } catch (error) {
        assert.equal(error, events);
        return {rejected:true, events};
      }
    }
    for (const missing of [false, true]) for (let stop = 0; stop <= 5; ++stop)
      assert.deepEqual(await observe(restored.run, missing, stop), await observe(original.run, missing, stop));
  }
  // The predicate's member lookup precedes its optional argument. Neither
  // the argument nor the unselected arm may observe a replacement method.
  for (const alternate of ['2', 'a.last?.m ?? 1']) for (const opt of [0, 1, 2]) {
    const code = `export function run(a) {
      return {x: Check.ok(a.item?.x) ? a.next?.n ?? 0 : ${alternate}};
    }`;
    const {text, row} = compile(`predicate-lookup-${alternate.length}-${opt}`, code, false,
      ['--merge-abc', '--target-api-version=12', '--opt-level=' + opt]);
    assert.ok(row.source_complete);
    const load = source => import('data:text/javascript,' + encodeURIComponent(
      'let Check; export function setup(obj) { Check = obj; }\n' + source));
    const original = await load(code), restored = await load(text);
    function observe(mod, item, stop) {
      const events = [], fault = {};
      function step(name, value) {
        events.push(name);
        if (name === stop) throw fault;
        return value;
      }
      let replaced = false;
      const check = {get ok() {
        const name = replaced ? 'replacement' : 'saved';
        return step('lookup', function (x) {
          events.push(this === check);
          return step(name, x);
        });
      }};
      mod.setup(check);
      const input = {
        get item() { replaced = true; return step('argument', item); },
        get next() { return step('yes', {n: null}); },
        get last() { return step('no', {m: 9}); },
      };
      try { return [events, mod.run(input)]; }
      catch (e) { assert.equal(e, fault); return [events, 'caught']; }
    }
    for (const item of [null, {x: true}, {x: false}])
      for (const stop of ['', 'lookup', 'argument', 'saved', 'yes', 'no'])
        assert.deepEqual(observe(restored, item, stop), observe(original, item, stop));
  }
  // A throw observes the last completed assignment. The method lookup
  // must precede the second item read even when that read replaces it.
  for (const asyncMode of [false, true]) for (const opt of [0, 1, 2]) {
    const code = `export ${asyncMode ? 'async ' : ''}function run(o, k) {
      let y = k;
      try {
        y = o.first();
        ${asyncMode ? 'y = o.second();' : ''}
        const z = o.item?.node.applyTo(0, o.item?.node.width("x") + 2);
        y = z;
        o.end();
        return z;
      } catch (e) { return y; }
    }`;
    const {text, row} = compile(`catch-argument-${asyncMode}-${opt}`, code, false,
      ['--merge-abc', '--target-api-version=12', '--opt-level=' + opt]);
    assert.ok(row.source_complete);
    const load = source => import('data:text/javascript,' + encodeURIComponent(source));
    const original = await load(code), restored = await load(text);
    async function observe(run, absent, failAt) {
      const events = [];
      function step(name, result) {
        events.push(name);
        if (events.length === failAt) throw new Error(name);
        return result;
      }
      let reads = 0;
      const node = {
        get applyTo() {
          const version = reads;
          return step('lookup', function (first, size) {
            return step(['apply', version, this === node, first, size], size);
          });
        },
        width(key) { return step(['width', this === node, key], 7); },
      };
      const o = {
        first() { return step('first', 11); },
        second() { return step('second', 23); },
        get item() { return step('item', ++reads === absent ? null : {node}); },
        end() { step('end'); },
      };
      return [await run(o, -1), events];
    }
    for (const absent of [0, 1, 2]) {
      const expected = await observe(original.run, absent, 0);
      assert.deepEqual(await observe(restored.run, absent, 0), expected);
      for (let at = 1; at <= expected[1].length; ++at)
        assert.deepEqual(await observe(restored.run, absent, at), await observe(original.run, absent, at));
    }
  }
  // Reading the argument can replace the binding after the callee was saved.
  for (const callee of ['scale', 'f']) for (const opt of [0, 1, 2]) {
    const code = `export function run(o, f, a) {
      try {
        Output.send({x: Flags.mode === "y" ? ${callee}((Store.read("x") || 0) / 2) : 0, y: 0});
      } catch (e) { return e; }
    }`;
    const {text, row} = compile(`arm-lookup-${callee}-${opt}`, code, false,
      ['--merge-abc', '--target-api-version=12', '--opt-level=' + opt]);
    assert.ok(row.source_complete);
    const load = source => import('data:text/javascript,' + encodeURIComponent(`
      let Output, Flags, Store, scale;
      export function setup(output, flags, store, fn) {
        Output = output; Flags = flags; Store = store; scale = fn;
      }
    ` + source));
    const original = await load(code), restored = await load(text);
    function observe(mod, mode, value, stop) {
      const log = [], marker = {};
      function step(name) {
        log.push(name);
        if (name === stop) throw marker;
      }
      const output = {get send() {
        step('lookup');
        return function (obj) { step('send'); log.push(this === output, obj); };
      }};
      const flags = {get mode() { step('mode'); return mode; }};
      const store = {read(key) {
        step('read');
        log.push(this === store, key);
        mod.setup(output, flags, store, () => step('replacement'));
        return value;
      }};
      function saved(n) { step('saved'); log.push(this === undefined); return n + 1; }
      mod.setup(output, flags, store, saved);
      const result = mod.run(null, saved);
      assert.ok(result === undefined || result === marker);
      return [log, result === marker];
    }
    for (const mode of ['n', 'y']) for (const value of [null, 8])
      for (const stop of ['', 'lookup', 'mode', 'read', 'saved', 'send'])
        assert.deepEqual(observe(restored, mode, value, stop), observe(original, mode, value, stop));
  }
  // A getter on the left of an enclosing arithmetic operation runs only
  // in the chosen arm, before the inner test and before numeric coercion.
  for (const opt of [0, 1, 2]) for (const reverse of [false, true]) {
    const arm = reverse ? 'cfg.y - cfg.x * (gate.high() ? a : b) * 2' :
      'cfg.y - (gate.high() ? a : b) * 2 - c * 2';
    const code = `import {gate} from "./gate.mjs";
      export function make(cfg) {
        return function run(o, alt) {
          try {
            const a = o.a ?? 0, b = o.b ?? 0, c = o.c ?? 0;
            o.log(a, b, c);
            const z = o.send(gate.open() ? ${reverse ? 'alt : ' + arm : arm + ' : alt'});
            return z;
          } catch (e) { throw e; }
        };
      }`;
    const {file, row} = compile(`arm-order-${opt}-${reverse}`, code, false,
      ['--merge-abc', '--target-api-version=12', '--opt-level=' + opt]);
    assert.ok(row.source_complete);
    const port = join(dirname(file), 'gate.mjs'), original = join(dirname(file), 'original.mjs');
    writeFileSync(port, 'export const gate = {};');
    writeFileSync(original, code);
    const {gate} = await import(pathToFileURL(port));
    const reference = await import(pathToFileURL(original)), restored = await import(pathToFileURL(file));
    function observe(make, open, high, stop) {
      const log = [], marker = {};
      function note(...args) {
        log.push(args);
        if (args[0] === stop) throw marker;
      }
      const o = {a: 3, b: 4, c: 1, log(...args) { note('log', ...args); },
        send(v) { note('send', this === o, v); return v; }};
      gate.open = () => { note('open'); o.send = () => note('replaced'); return open; };
      gate.high = () => { note('high'); return high; };
      const run = make({
        get y() { note('y'); return {valueOf() { note('convert'); return 31; }}; },
        get x() { note('x'); return 3; }
      });
      try { note('result', run(o, 9)); }
      catch (error) { assert.equal(error, marker); log.push('caught'); }
      return log;
    }
    for (const open of [false, true]) for (const high of [false, true])
      for (const stop of ['', 'open', 'y', 'x', 'high', 'convert', 'send'])
        assert.deepEqual(observe(restored.make, open, high, stop), observe(reference.make, open, high, stop));
  }
  // A super result can be stored in a captured binding before a callback.
  // A later construction can return that binding without calling super again.
  for (const opt of [0, 1, 2]) for (const spread of [false, true]) for (const separate of [false, true]) {
    const args = spread ? '...args' : 'x';
    const code = `export function make(Base, notify) {
      let cache;
      return class extends Base {
        constructor(${args}) {
          if (!cache) {
            ${separate ? 'super(' + args + '); cache = this;' : 'cache = super(' + args + ');'}
            notify(cache);
          }
          return cache;
        }
      };
    }`;
    const {text, row} = compile(`receiver-use-${opt}-${spread}-${separate}`, code, false,
      ['--merge-abc', '--target-api-version=12', '--opt-level=' + opt]);
    assert.ok(row.source_complete);
    const load = source => import('data:text/javascript,' + encodeURIComponent(source));
    const original = await load(code), restored = await load(text);
    function observe(make, mode) {
      const log = [], marker = {}, replacement = {};
      let saved;
      class Base {
        constructor(...values) {
          log.push(['base', ...values]);
          if (mode === 'base') throw marker;
          if (mode === 'replace') return replacement;
        }
      }
      const Sub = make(Base, value => {
        saved = value;
        log.push(['notify', value === replacement, value instanceof Sub]);
        if (mode === 'notify') throw marker;
      });
      for (const n of [1, 2]) {
        try { log.push(['result', new Sub(n, 3) === saved]); }
        catch (error) { assert.equal(error, marker); log.push('throw'); }
      }
      return log;
    }
    for (const mode of ['normal', 'base', 'replace', 'notify'])
      assert.deepEqual(observe(restored.make, mode), observe(original.make, mode));
  }
  // A later literal's nested conditions share the predicate's catch state.
  // The earlier call still has to retain its lookup before testing the argument.
  for (const opt of [0, 1, 2]) for (const optional of [false, true]) {
    const code = `import {a, b} from "./ports.mjs";
      export async function run(x, cb) {
        let saved;
        try {
          const r = await b.send(x.test() ? a.y : a.z, x.read().q, x.read().r);
          saved = x.mark();
          cb${optional ? '?.' : ''}({${optional ? 'ok:true,' : ''}item:r?.key?.v});
        } finally { x.done(saved); }
      }`;
    const {file, row} = compile(`nested-dispatch-${opt}-${optional}`, code, false,
      ['--merge-abc', '--target-api-version=12', '--opt-level=' + opt]);
    assert.ok(row.source_complete);
    const ports = join(dirname(file), 'ports.mjs'), original = join(dirname(file), 'original.mjs');
    writeFileSync(ports, 'export const a = {y:1,z:2}, b = {};');
    writeFileSync(original, code);
    const {b} = await import(pathToFileURL(ports));
    const reference = await import(pathToFileURL(original)), restored = await import(pathToFileURL(file));
    async function observe(run, mode, stop) {
      const log = [], marker = {};
      function note(name, ...args) {
        log.push([name, ...args]);
        if (name === stop) throw marker;
      }
      const leaf = {get v() { note('v'); return 9; }};
      const result = {get key() { note('key'); return mode === 1 ? null : leaf; }};
      b.send = async function(...args) {
        note('send', this === b, ...args);
        return mode === 0 ? null : result;
      };
      const x = {
        test() { note('test'); b.send = () => note('replacement'); return mode === 2; },
        read() { note('read'); return {q:3, r:4}; },
        mark() { note('mark'); return 5; },
        done(v) { note('done', v); }
      };
      try { await run(x, optional && mode === 3 ? null : value => note('callback', value)); }
      catch (error) { assert.equal(error, marker); log.push('threw'); }
      return log;
    }
    for (const mode of [0, 1, 2, 3]) for (const stop of ['', 'test', 'read', 'send', 'mark', 'key', 'v', 'callback'])
      assert.deepEqual(await observe(restored.run, mode, stop), await observe(reference.run, mode, stop));
  }
  // A selection after a chained call must preserve the earlier lookup
  // across suspension. Moving the lookup after await changes the method.
  for (const opt of [0, 1, 2]) for (const late of [false, true]) for (const optional of [false, true]) {
    const code = `export async function run(b, a, x) {
      const c = b.set(${optional ? 'x?.k' : 'x.k ?? null'});
      ${late ? 'const v = await a?.fetch(); c.put(v)' : 'c.put(await a?.fetch())'}
        .first(${optional ? 'x?.v' : 'x.v ?? 1'});
      return b;
    }`;
    const {text, row} = compile(`await-chain-${opt}-${late}-${optional}`, code, false,
      ['--merge-abc', '--target-api-version=12', '--opt-level=' + opt]);
    assert.ok(row.source_complete);
    const load = source => import('data:text/javascript,' + encodeURIComponent(source));
    const original = await load(code), restored = await load(text);
    async function observe(run, absent, stop) {
      const log = [], marker = {};
      let changed = false;
      function note(name, ...args) {
        log.push([name, ...args]);
        if (name === stop) throw marker;
      }
      const end = {first(v) { note('first', this === end, v); }};
      const c = {get put() {
        note('lookup');
        const replaced = changed;
        return function(v) { note('put', this === c, replaced, v); return end; };
      }};
      const b = {set(k) { note('set', this === b, k); return c; }};
      const a = {async fetch() { note('fetch'); await 0; changed = true; return 7; }};
      const x = {get k() { note('k'); return null; }, get v() { note('v'); return undefined; }};
      try { assert.equal(await run(b, absent ? null : a, x), b); }
      catch (error) { assert.equal(error, marker); log.push('threw'); }
      return log;
    }
    for (const absent of [false, true]) for (const stop of ['', 'k', 'set', 'lookup', 'fetch', 'put', 'v', 'first'])
      assert.deepEqual(await observe(restored.run, absent, stop), await observe(original.run, absent, stop));
  }
  // Each branch needs its own method lookup before the optional argument.
  // A later getter can replace that method or throw before the invocation.
  for (const branches of [2, 3]) for (const opt of [0, 1, 2]) {
    const third = branches === 3 ?
      'if (mode === 2) { o.open(o.id)?.put(o.key + o.child?.z, o.now()); return; }' : '';
    const code = `export async function run(o, mode) {
      ${third}
      if (mode) { o.open(o.id)?.put(o.key + o.child?.y, o.now()); return; }
      if (!o) return;
      await o.open(o.id)?.put(o.key + "_" + o.child?.x, o.now());
    }`;
    const {text, row} = compile(`branch-calls-${branches}-${opt}`, code, false,
      ['--merge-abc', '--target-api-version=18', '--opt-level=' + opt]);
    assert.ok(row.source_complete);
    const load = source => import('data:text/javascript,' + encodeURIComponent(source));
    const original = await load(code), restored = await load(text);
    async function observe(run, mode, absent, stop) {
      const events = [], marker = {};
      function note(...args) {
        events.push(args);
        if (events.length === stop) throw marker;
      }
      let method = function(key, stamp) { note('call', this === target, key, stamp); };
      const target = {get put() { note('lookup'); return method; }};
      const o = {
        get id() { note('id'); return 4; },
        open(id) { note('open', this === o, id); return absent === 'target' ? null : target; },
        get key() { note('key'); method = () => note('replacement'); return 'k'; },
        get child() { note('child'); return absent === 'child' ? null : {x: 1, y: 2, z: 3}; },
        now() { note('now', this === o); return 8; },
      };
      try { await run(o, mode); }
      catch (error) { assert.equal(error, marker); events.push(['throw']); }
      return events;
    }
    for (let mode = 0; mode < branches; ++mode)
      for (const absent of ['target', 'child', 'neither'])
        for (let stop = 0; stop <= 7; ++stop)
          assert.deepEqual(await observe(restored.run, mode, absent, stop),
            await observe(original.run, mode, absent, stop));
  }
  // A captured derived receiver has a checked this load. Only Get and
  // Set observe its value. A separate argument must still observe the receiver.
  for (const [name, args] of [
    ['prefix', 'o.x, ++this.n'], ['postfix', 'o.x, this.n++'],
    ['extra', 'this, this.n++'],
  ]) for (const opt of [0, 1, 2]) {
    const code = `export class Run extends Object {
      constructor(o) { super(); const go = () => { o.f(${args}); }; go(); }
    }`;
    const {text, row} = compile(`receiver-${name}-${opt}`, code, false,
      ['--merge-abc', '--target-api-version=12', '--opt-level=' + opt]);
    assert.ok(row.source_complete);
    const load = source => import('data:text/javascript,' + encodeURIComponent(source));
    const original = await load(code), restored = await load(text);
    function observe(Run, failAt) {
      const events = [], marker = {};
      function note(...args) {
        events.push(args);
        if (events.length === failAt) throw marker;
      }
      let value = 3, receiver;
      Object.defineProperty(Run.prototype, 'n', {
        configurable: true,
        get() { receiver = this; note('get'); return value; },
        set(next) { note('set', this === receiver, next); value = next; },
      });
      const arg = {
        get x() { note('argument'); return 5; },
        get f() {
          note('lookup');
          return function(a, b) { note('call', this === arg, a === receiver ? 'receiver' : a, b); };
        },
      };
      try { note('done', new Run(arg) === receiver); }
      catch (error) { assert.equal(error, marker); events.push(['throw']); }
      return {events, value};
    }
    for (let stop = 0; stop <= 5; ++stop)
      assert.deepEqual(observe(restored.Run, stop), observe(original.Run, stop), name);
  }
  // The constructor lookup precedes both argument selections. A getter
  // may replace that constructor before the second read or abort the call.
  for (const [name, code] of [
    ['caught', 'export function run(o) { try { o.go(); } catch (e) { o.f(new ProbeBox(e?.x, "err" + e?.x + "!")); } }'],
    ['async', 'export async function run(o, e) { o.f(new o.Type(e?.x, "err" + e?.x + "!")); }'],
  ]) for (const opt of [0, 1, 2]) {
    const {text, row} = compile(`construct-${name}-${opt}`, code, false,
      ['--merge-abc', '--target-api-version=12', '--opt-level=' + opt]);
    assert.ok(row.source_complete);
    const load = source => import('data:text/javascript,' + encodeURIComponent(source));
    const original = await load(code), recovered = await load(text);
    async function observe(run, absent, failAt) {
      const events = [], marker = {};
      function note(...event) {
        events.push(event);
        if (events.length === failAt) throw marker;
      }
      class Box {
        constructor(first, second) { note('construct', new.target === Box, first, second); }
      }
      let type = Box, reads = 0;
      const e = absent ? null : {get x() {
        note('argument');
        type = null;
        return ++reads;
      }};
      const o = {
        go() { throw e; },
        get f() {
          note('lookup');
          return function(value) { note('call', this === o, value instanceof Box); };
        },
        get Type() { note('constructor'); return type; },
      };
      const previous = Object.getOwnPropertyDescriptor(globalThis, 'ProbeBox');
      Object.defineProperty(globalThis, 'ProbeBox', {configurable: true, get() { return o.Type; }});
      try {
        await run(o, e);
      } catch (error) {
        assert.equal(error, marker);
        events.push(['aborted']);
      } finally {
        if (previous) Object.defineProperty(globalThis, 'ProbeBox', previous);
        else delete globalThis.ProbeBox;
      }
      return events;
    }
    for (const absent of [false, true]) {
      const events = await observe(original.run, absent, 0);
      for (let fail = 0; fail <= events.length; ++fail)
        assert.deepEqual(await observe(recovered.run, absent, fail), await observe(original.run, absent, fail));
    }
  }
  // The earlier selection belongs to the argument of the inner call.
  // Looking up the outer method must wait for that call to finish.
  for (const [name, expression] of [
    ['pair', '"=" + (a.x ?? "") + (a.y ?? "")'],
    ['nested', '"=" + h.g(h.v) + (a.x ?? "") + "/" + (a.y ?? "") + ":" + (a.z ?? "") + "."'],
  ]) for (const opt of [0, 1, 2]) {
    const code = `export function run(o, a, h) {
      try { return o.f(${expression}).finish(); } catch (error) { return error; }
    }`;
    const {text, row} = compile(`argument-${name}-${opt}`, code, false,
      ['--merge-abc', '--target-api-version=12', '--opt-level=' + opt]);
    assert.ok(row.source_complete);
    const load = source => import('data:text/javascript,' + encodeURIComponent(source));
    const original = await load(code), recovered = await load(text);
    function observe(run, x, failAt, replace) {
      const events = [], marker = {};
      function event(...args) {
        events.push(args);
        if (events.length === failAt) throw marker;
      }
      const output = {get finish() {
        event('lookup finish');
        return function() { event('finish', this === output); return 42; };
      }};
      const o = {get f() {
        event('lookup f');
        return function(value) { event('call', this === o, value); return output; };
      }};
      const h = {get v() { event('v'); return 3; }, g(v) { event('g', this === h, v); return v; }};
      const a = {
        get x() {
          event('x');
          if (replace) Object.defineProperty(o, 'f', {value: null});
          return x;
        },
        get y() { event('y'); return {[Symbol.toPrimitive]() { event('convert'); return 7; }}; },
        get z() { event('z'); return undefined; },
      };
      const result = run(o, a, h);
      return [events, result === marker ? 'caught' : result];
    }
    for (const x of [null, undefined, 0, false, 'ok']) for (const replace of [false, true]) {
      const [trace] = observe(original.run, x, 0, replace);
      for (let i = 0; i <= trace.length; ++i)
        assert.deepEqual(observe(recovered.run, x, i, replace), observe(original.run, x, i, replace));
    }
  }
  // A saved call and a later conditional both need selections. Discovery
  // of the first must not displace the second on independent replay.
  for (const [name, read, condition] of [
    ['independent', 'o.y', 'q && !ok ? true : false'],
    ['inverted', 'o.read(o.y)', '!q || ok ? false : true'],
    ['short', 'o.y', 'q && !ok'],
  ]) {
    const code = `export function run(o) {
      let v;
      const result = o.send(o.x, !o.test(v = ${read}, null) || o.test(v, void o.t) ? void o.t : o.j);
      const ok = o.flag;
      let q = o.active;
      if (q) q = o.send((v = o.x) !== null && o.test(v, void o.t) ? void o.t : o.y, o.y);
      if (${condition}) o.work();
      try { return result.x; } catch (error) { return error; }
    }`;
    const {file, row} = compile(name, code, true, ['--merge-abc', '--record-name=' + name]);
    assert.equal(row.source_status, 0);
    const original = await import('data:text/javascript,' + encodeURIComponent(code));
    const restored = await import(pathToFileURL(file));
    function evaluate(run, active, flag, y, stop) {
      const events = [];
      function note(...args) {
        events.push(args);
        if (events.length === stop) throw events;
      }
      const target = {
        active, flag, y, x:flag ? null : 4, j:9,
        get t() { note('discard'); return 1; },
        read(x) { note('read', x); return x; },
        test(x, other) { note('test', x, other); return x !== other; },
        work() { note('work'); },
        get send() {
          note('lookup');
          return function(x, value) {
            note('call', this === target, x, value);
            return {get x() { note('result'); return value; }};
          };
        },
      };
      try {
        const value = run(target);
        return {events, value:value === events ? 'caught' : value};
      } catch (error) {
        assert.equal(error, events);
        return {events, threw:true};
      }
    }
    for (const active of [true, false]) for (const flag of [true, false]) for (const y of [null, undefined, 3])
      for (let stop = 0; stop <= 16; ++stop)
        assert.deepEqual(evaluate(restored.run, active, flag, y, stop), evaluate(original.run, active, flag, y, stop));
  }
  const spec = '@normalized:N&&&@scope/demo/lib&1.2';
  const {read, row} = compile('requests', 'import {thing} from "' + spec +
    '"; import {other} from "./peer.js"; export const result = [thing, other];', true);
  const dependency = read('dependencies.json').records.find(r => r.entity === row.entity);
  assert.equal(dependency.bundle_descriptor_required, true);
  const requests = dependency.requests;
  assert.deepEqual(requests.find(r => r.raw === spec), {raw: spec, path:'@scope/demo/lib', package:'@scope/demo', version:'1.2'});
  assert.deepEqual(requests.find(r => r.raw === './peer.js'), {raw:'./peer.js'});
} finally {
  rmSync(root, {recursive:true, force:true});
}
