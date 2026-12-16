// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';

const [structure, compiler, oracle] = process.argv.slice(2);
const directory = mkdtempSync(join(tmpdir(), 'abcd-renewed-frame-join-'));
const cause = [
  {domain: 'abcd::source::PhasedMethodError', value: 2},
  {domain: 'abcd::analysis::EnvironmentFlowError', value: 4},
  {domain: 'abcd::analysis::EnvironmentRenewalError', value: 9},
];
const load = source => import('data:text/javascript,' + encodeURIComponent(source));
const emitFinally = statement => `try { ${statement} } finally { ++limit; }`;
const compile = (input, abc, level, api, module = true) => execFileSync(compiler, ['--extension=js',
  ...(module ? ['--module', '--merge-abc'] : []),
  ...(api ? [`--target-api-version=${api}`, ...(module ? ['--record-name=fixture'] : [])] : []),
  `--opt-level=${level}`, `--output=${abc}`, input]);
const recover = (label, level, program, api) => {
  const input = join(directory, label + '.js');
  const abc = join(directory, label + '.abc');
  const output = join(directory, label);
  writeFileSync(input, program);
  compile(input, abc, level, api);
  execFileSync(structure, [abc, output, '--debug-artifacts', '--workers', '8']);
  const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
  const record = records.find(row => row.source_status !== 2);
  return {record, output, abc};
};

// A rethrow crosses two independently captured loop scopes. Compare
// ordinary lexical behavior without claiming a physical pop certificate.
async function observeNested(Fixture, mode) {
  const saved = [], events = [];
  const marker = {}, resumed = {};
  function* sequence(label, items) {
    try { yield* items; } finally { events.push(label); }
  }
  const rows = [sequence('left', [[1], [2]]), sequence('right', [[3]])];
  const visit = value => {
    if (value === marker) {
      events.push('caught');
      return mode === 'resume-failure' ? Promise.reject(resumed) : Promise.resolve();
    }
    if (typeof value !== 'function') return events.push(value);
    saved.push(value);
    if (value()[0] !== 2) return false;
    if (mode === 'reject' || mode === 'resume-failure') return Promise.reject(marker);
    return mode === 'return';
  };
  let result;
  try { result = await new Fixture().run(sequence('outer', rows), visit); }
  catch (error) {
    assert.ok(error === marker || error === resumed);
    result = error === marker ? 'rejected' : 'resume-failure';
  }
  return {result, events, saved: saved.map(read => {
    const value = read();
    return rows.includes(value) ? rows.indexOf(value) : value;
  })};
}

try {
  // After an abrupt exit restores the iteration environment, the ordinary
  // module read and the new closure must agree on the receiver's lifetime.
  for (const level of [0, 1, 2]) for (const asyncMethod of [false, true])
    for (const capture of ['direct', 'deferred', 'local', 'iteration']) {
      const deferred = capture !== 'direct';
      const local = capture === 'local' || capture === 'iteration';
      const label = 'renewed-capture-' + [level, asyncMethod, capture].join('-');
      const program = `const marker = 9;
        export function keep() { return marker; }
        export class Task {
          ${asyncMethod ? 'async' : ''} run(h) {
            const owner = this;
            h.save(() => owner);
            try {
              for (let i = 0; i < 2; ++i) {
                if (h.stop(i)) return owner;
                const sample = h.work(i);
                h.save(() => ${capture === 'iteration' ? 'sample + i' : 'sample'});
              }
            } finally { h.done(); }
            return h.finish(${local ? 'owner' : 'marker'}, ${deferred ? '() => owner' : 'owner'});
          }
        }`;
      const {record, output} = recover(label, level, program, 24);
      assert.equal(record.source_status, deferred ? 5 : 0, label);
      const text = readFileSync(join(output, record.approximate_source ?? record.source), 'utf8');
      assert.doesNotMatch(text, /UNRECOVERED/);
      if (deferred) assert.match(text, /APPROXIMATE.*unresolved frame join/);
      const observe = async (Task, mode) => {
        const owner = new Task(), saved = [], log = [];
        const hooks = {
          save(fn) { saved.push(fn); },
          stop(i) { return i === 1 && mode === 'stop'; },
          work(i) { if (mode === 'work') throw Error('work'); return i + 3; },
          done() { log.push('done'); if (mode === 'done') throw Error('done'); },
          finish(n, target) { log.push(n === owner ? 'owner' : n); return deferred ? target() : target; },
        };
        try { log.push(await owner.run(hooks) === owner); }
        catch (error) { log.push(error.message); }
        return [log, saved.map(read => { const x = read(); return x === owner ? 'owner' : x; })];
      };
      const original = await load(program), recovered = await load(text);
      for (const mode of ['normal', 'stop', 'work', 'done'])
        assert.deepEqual(await observe(recovered.Task, mode), await observe(original.Task, mode), label);
    }

  // A captured loop body can exit into cleanup with different frame tails.
  // Keep a direct loader read separate from a choice between ordinary cells.
  for (const level of [0, 1, 2]) for (const loop of ['while', 'for-of', 'nested']) {
    for (const captured of [false, true]) {
      const label = 'closure-tail-' + [level, loop, captured].join('-');
      const single = 'const v = h.work(x); h.save(() => v); if (h.stop()) return v;';
      const body = loop === 'while' ? 'while (h.test()) { const x = h.next(); ' + single + ' }'
        : loop === 'for-of' ? 'for (const x of h.left) { ' + single + ' }'
        : `for (const x of h.left) {
            h.save(() => x);
            for (const y of h.right) {
              ${captured ? 'h.save(() => y);' : ''}
              if (h.stop()) return 2;
            }
          }`;
      const source = loop === 'nested'
        ? `export function run(h) { try { ${body} } catch (e) { h.fail(e); } return 0; }`
        : `let key = {}; export function keep() { return key; }
           export function run(h) {
             let outer = h;
             h.save(() => outer);
             try { ${body} } finally { h.fail(${captured ? 'outer' : 'key'}); }
             return 0;
           }`;
      const {record, output} = recover(label, level, source, 18);
      const approximate = loop === 'nested' || captured;
      assert.equal(record.source_status, approximate ? 5 : 0, label);
      const text = readFileSync(join(output, record.approximate_source ?? record.source), 'utf8');
      assert.doesNotMatch(text, /UNRECOVERED/);
      if (approximate) assert.match(text, /APPROXIMATE.*ordinary lexical bindings/);
      const observe = (mod, mode) => {
        let index = 0;
        const saved = [], trace = [], fault = {};
        const h = {
          left: [1, 2], right: [3, 4],
          test() { return index < 2; }, next() { return ++index; },
          save(fn) { saved.push(fn); }, work(x) { return x + 1; },
          stop() { if (mode === 'throw') throw fault; return mode === 'return'; },
          fail(x) { trace.push(x === fault ? 'fault' : x === h ? 'owner' : x === mod.keep?.() ? 'key' : 'other'); },
        };
        try { trace.push(mod.run(h)); } catch (e) { trace.push(e === fault ? 'thrown' : 'unexpected'); }
        return [trace, saved.map(fn => { const v = fn(); return v === h ? 'owner' : v; })];
      };
      const original = await load(source), recovered = await load(text);
      for (const mode of ['exhaust', 'return', 'throw'])
        assert.deepEqual(observe(recovered, mode), observe(original, mode), label + mode);
    }
  }

  // A deferred closure cannot use a selector designed for immediate reads.
  // Exercise ordinary source behavior separately from the physical frame claim.
  for (const level of [0, 1, 2]) for (const variant of ['outer', 'module', 'plain']) {
    const label = 'deferred-' + variant + level;
    const program = `let extra = 3;
      export class Fixture {
        async run(rows, visit) {
          let root = rows;
          visit(() => root);
          try {
            for (const row of rows) {
              ${variant === 'plain' ? '' : 'visit(() => row);'}
              for (const item of row) if (await visit(item)) return item;
            }
          } catch (error) {
            ${variant === 'module' ? 'visit(extra);' : ''}
            visit(() => root);
            return root;
          }
        }
      }`;
    const {record, output} = recover(label, level, program, 18);
    assert.equal(record.source_status, variant === 'plain' ? 0 : 5, label);
    const text = readFileSync(join(output, record.approximate_source ?? record.source), 'utf8');
    if (variant !== 'plain') assert.match(text, /APPROXIMATE.*unresolved frame join/);
    const observe = async (Fixture, fail) => {
      const rows = [[1], [2]], saved = [], events = [];
      const result = await new Fixture().run(rows, value => {
        if (typeof value === 'function') { saved.push(value); return; }
        events.push(value);
        if (fail && value === 2) throw new Error('stop');
        return false;
      });
      return {events, returned: result === rows,
        reads: saved.map(read => { const value = read(); return value === rows ? 'root' : rows.indexOf(value); })};
    };
    const expected = await load(program), actual = await load(text);
    for (const fail of [false, true])
      assert.deepEqual(await observe(actual.Fixture, fail), await observe(expected.Fixture, fail), label);
  }
  for (const level of [0, 1, 2]) for (const variant of ['pair', 'tail', 'capture', 'await-read', 'await-throw', 'await-capture']) {
    const body = `for (const row of rows) {
      visit(() => row);
      for (const item of row) {
        let current = item;
        const get = () => current;
        if (await visit(get)) return get();
        ${variant === 'tail' ? 'for (const value of item) visit(value);' : ''}
      }
    }`;
    const handler = {
      capture: 'visit(() => error); throw error;',
      'await-capture': 'await visit(error); visit(() => error); throw error;',
      'await-read': 'await visit(error); return root;',
      'await-throw': 'await visit(error); throw error;',
    }[variant];
    const program = `${variant === "await-read" ? "let root = 3;" : ""}
    export class Fixture { async run(rows, visit) {
      ${handler ? `try { ${body} } catch (error) { ${handler} }` : body}
    }}`;
    const label = `rethrow-${variant}-O${level}`;
    const {record, output} = recover(label, level, program, 18);
    if (variant === 'capture' || variant === 'await-capture') {
      assert.equal(record.source_status, 4, label);
      assert.deepEqual(record.source_omitted_members[0].causes, cause, label);
      continue;
    }
    assert.equal(record.source_status, 5, label);
    assert.equal(record.source_omitted_members, undefined);
    const text = readFileSync(join(output, record.approximate_source), 'utf8');
    assert.match(text, /APPROXIMATE/);
    const original = await load(program), emitted = await load(text);
    for (const mode of ['exhaust', 'return', 'reject', 'resume-failure'])
      assert.deepEqual(await observeNested(emitted.Fixture, mode), await observeNested(original.Fixture, mode), label);
  }
  for (const level of [0, 1, 2]) for (const outerFinally of [true, false]) {
    const statements = `const read = () => i;
      consume(read);
      if (await decide(read)) return;`;
    const loop = body => `for (let i = 0; i < limit; ++i) { ${body} }`;
    const program = `let outer = { label: "root" };
      class Fixture {
        static intact(value) { return value + 1; }
        static async run(limit, consume, decide) {
          try { ${outerFinally ? emitFinally(loop(statements)) : loop(emitFinally(statements))} }
          catch (error) { return consume(error, outer); }
          return outer;
        }
      }
      export { Fixture };`;
    const label = `${outerFinally ? 'outside' : 'inside'}-O${level}`;
    const {record, output} = recover(label, level, program);
    assert.equal(record.source_status, 0, label);
    const source = readFileSync(join(output, record.source), 'utf8');
    const {Fixture} = await load(source);
    assert.equal(Fixture.intact(5), 6, label);
    const original = (await load(program)).Fixture;
    const arrivals = ['empty', 'returned', 'rejected', 'thrown'];
    // The inner finally increments the limit on every iteration.
    if (outerFinally) arrivals.push('exhausted');
    for (const arrival of arrivals) {
      const observe = async target => {
        const marker = {};
        const reads = [];
        const result = await target.run(arrival === 'empty' ? 0 : 2, (value, outer) => {
          if (value === marker) return outer.label;
          assert.ok(reads.length < 2, label);
          reads.push(value);
        }, read => {
          if (read() === 0) return false;
          if (arrival === 'thrown') throw marker;
          if (arrival === 'rejected') return Promise.reject(marker);
          return arrival === 'returned';
        });
        return {result, reads: reads.map(read => read())};
      };
      assert.deepEqual(await observe(Fixture), await observe(original), `${label}/${arrival}`);
    }
  }
  const repeated = `let root = {label: "root"};
    class Fixture {
      static run(consume, decide) {
        for (let i = 0; i < 3; ++i) {
          const read = () => i;
          try { decide(read); }
          catch (error) { consume(read, error, root); }
        }
      }
    }
    export {Fixture};`;
  const trace = ({Fixture}) => {
    const saved = [];
    const handled = [];
    Fixture.run((read, error, root) => handled.push({read, message: error.message, root: root.label}), read => {
      saved.push(read);
      if (read() !== 1) throw Error('visit ' + read());
    });
    return {values: saved.map(read => read()),
      handled: handled.map(({read, message, root}) => [read(), message, root])};
  };
  const expected = {values: [0, 1, 2], handled: [[0, 'visit 0', 'root'], [2, 'visit 2', 'root']]};
  assert.deepEqual(trace(await load(repeated)), expected);
  for (const level of [0, 1, 2]) {
    const label = `repeat-O${level}`;
    const {record, output} = recover(label, level, repeated);
    assert.equal(record.source_status, 0, label);
    const source = readFileSync(join(output, record.source), 'utf8');
    assert.deepEqual(trace(await load(source)), expected, label);
  }

  const numericProgram = (capture, update) => `let root = {label: "root"};
    class Fixture {
      static intact(value) { return value + 1; }
      static async run(limit, consume, decide) {
        let n = 3;
        try {
          try {
            for (let i = 0; i < n; ++i) {
              ${capture === 'register' ? 'const current = i;' : ''}
              const read = () => ${capture === 'register' ? 'current' : 'i'};
              consume(read);
              if (await decide(read)) return ["returned", i];
            }
          } finally { ${update} }
        } catch (error) { return ["caught", consume(error, root)]; }
        return ["done", n];
      }
    }
    export {Fixture};`;
  const observeNumeric = async ({Fixture}, mode, limit = 0) => {
    const reads = [];
    const errors = [];
    const result = await Fixture.run(limit, (value, root) => {
      if (root) {
        errors.push([value.name, root.label]);
        return value.message;
      }
      reads.push(value);
    }, read => {
      if (mode === 'throw' && read() === 1) throw new RangeError('decision');
      if (mode === 'reject' && read() === 1) return Promise.reject(new RangeError('decision'));
      return mode === 'return' && read() === 1;
    });
    return {result, errors, captures: reads.map(read => read())};
  };
  for (const level of [0, 1, 2]) {
    for (const capture of ['register', 'lexical']) {
      const label = `number-${capture}-O${level}`;
      const program = numericProgram(capture, '++n;');
      const {record, output} = recover(label, level, program);
      assert.equal(record.source_status, 0, label);
      const original = await load(program);
      const emitted = await load(readFileSync(join(output, record.source), 'utf8'));
      for (const mode of ['exhaust', 'return', 'throw', 'reject']) {
        const expected = await observeNumeric(original, mode);
        if (mode === 'throw' || mode === 'reject') {
          assert.deepEqual(expected, {result: ['caught', 'decision'], errors: [['RangeError', 'root']],
            captures: [0, 1]}, `${label}/${mode}`);
        }
        assert.deepEqual(await observeNumeric(emitted, mode), expected, `${label}/${mode}`);
      }
    }
    const label = `conversion-O${level}`;
    const program = numericProgram('register', '++limit; limit + 1;');
    const {record} = recover(label, level, program);
    assert.equal(record.source_status, 4, label);
    assert.deepEqual(record.source_omitted_members[0].causes, cause, label);
    const original = await load(program);
    const valueOf = {valueOf() { throw new RangeError('conversion'); }};
    const converted = await observeNumeric(original, 'exhaust', valueOf);
    assert.deepEqual(converted, {result: ['caught', 'conversion'], errors: [['RangeError', 'root']],
      captures: [0, 1, 2]}, label);
    const mixed = await observeNumeric(original, 'exhaust', 1n);
    assert.equal(mixed.result[0], 'caught', label);
    assert.deepEqual(mixed.errors, [['TypeError', 'root']], label);
    assert.deepEqual(mixed.captures, [0, 1, 2], label);
  }

  const closureProgram = (nested, capture, rethrow) => {
    const setup = capture === 'item' ? 'let item = box.items[index];' : '';
    const selected = capture === 'item' ? 'item' : 'index';
    const statements = `
      hooks.record(() => state);
      try {
        for (let index = box.start; index < box.limit; ++index) {
          ${setup}
          hooks.record(() => ${selected});
          if (hooks.check(${selected})) return ${selected};
        }
        return -1;
      } ${rethrow ? 'catch (error) { hooks.failure(error); throw error; }' : ''}
      finally { hooks.finish(box.final, state); }`;
    return nested
      ? `export function create(hooks) { return function run(box, state) { ${statements} }; }`
      : `export function run(hooks, box, state) { ${statements} }`;
  };
  const observeClosure = (program, decision, fault) => {
    const scope = {};
    const marker = {};
    const trace = [];
    const captures = [];
    const event = (name, value) => {
      trace.push(name);
      if (name === fault) throw marker;
      return value;
    };
    const hooks = {
      record(read) { event('record'); captures.push(read); },
      check(value) { return event('check', decision === 'return' && value === 1); },
      failure(error) { event(error === marker ? 'catch' : 'different error'); },
      finish(value, state) {
        if (state !== scope) trace.push('different frame');
        event('finish', value);
      },
    };
    const box = {
      get start() { return event('start', 0); },
      get limit() { return event('limit', decision === 'empty' ? 0 : 3); },
      get items() { return event('items', [0, 1, 2]); },
      get final() { return event('final', 17); },
    };
    let result;
    try { result = program.create ? program.create(hooks)(box, scope) : program.run(hooks, box, scope); }
    catch (error) { result = error === marker ? 'threw' : ['unexpected', error?.name]; }
    return {result, trace, captures: captures.map(read => {
      const value = read();
      return value === scope ? 'scope' : value;
    })};
  };
  const decisions = ['empty', 'return', 'exhaust'];
  const jsFaults = [undefined, 'start', 'limit', 'items', 'record', 'check'];
  const arkFaults = [...jsFaults, 'final', 'finish'];
  const observeArk = (driver, abc, exported) => {
    const result = execFileSync(oracle, [driver, abc, 'fixture', exported], {encoding: 'utf8'});
    const prefix = 'ABCD-ARK-TRACE ';
    const trace = result.split('\n').find(line => line.startsWith(prefix));
    assert.ok(trace, result);
    return JSON.parse(trace.slice(prefix.length));
  };
  const drivers = new Map();
  if (oracle) for (const api of [18, 24]) {
    const path = join(directory, `trace-${api}.js`);
    const abc = join(directory, `trace-${api}.abc`);
    writeFileSync(path, `const observe = ${observeClosure.toString()};
      const run = globalThis.abcdOracleConstructor;
      const program = run.length === 1 ? {create: run} : {run};
      const traces = [];
      for (const decision of ${JSON.stringify(decisions)})
        for (const fault of ${JSON.stringify(arkFaults)}) traces.push(observe(program, decision, fault));
      globalThis.abcdOracleTrace = JSON.stringify(traces);`);
    compile(path, abc, 0, api, false);
    drivers.set(api, abc);
  }
  let closureChecks = 0, arkChecks = 0;
  for (const nested of [false, true]) for (const capture of ['index', 'item'])
    for (const rethrow of [false, true]) for (const api of [18, 24]) for (const level of [0, 1, 2]) {
      const label = `closure-${nested ? 'nested' : 'export'}-${capture}-${rethrow}-${api}-O${level}`;
      const program = closureProgram(nested, capture, rethrow);
      const {record, output, abc} = recover(label, level, program, api);
      assert.equal(record.source_status, 0, `${label}: ${JSON.stringify(record.source_failure)}`);
      const original = await load(program);
      const recovered = join(output, record.source);
      const emitted = await load(readFileSync(recovered, 'utf8'));
      for (const decision of decisions) for (const fault of jsFaults) {
        assert.deepEqual(observeClosure(emitted, decision, fault), observeClosure(original, decision, fault),
          `${label}/${decision}/${fault}`);
        ++closureChecks;
      }
      if (oracle) {
        // The pinned compiler emits repeated cleanup on some abrupt paths.
        // Compare these paths against the original ABC in Ark.
        const roundtrip = join(directory, `${label}-roundtrip.abc`);
        compile(recovered, roundtrip, level, api);
        const exported = nested ? 'create' : 'run';
        const expected = observeArk(drivers.get(api), abc, exported);
        const actual = observeArk(drivers.get(api), roundtrip, exported);
        assert.deepEqual(actual, expected, label);
        arkChecks += expected.length;
      }
    }
  console.log(`${closureChecks} Node and ${arkChecks} Ark closure cleanup comparisons`);
} finally {
  rmSync(directory, {recursive: true, force: true});
}
