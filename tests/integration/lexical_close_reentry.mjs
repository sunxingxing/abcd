// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync, spawnSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const [structure, compiler, ...options] = process.argv.slice(2);
const ark = options[0] === '--semantic' ? undefined : options[0];
const semanticAt = options.indexOf('--semantic');
const semantic = semanticAt === -1 ? undefined : options[semanticAt + 1];
const directory = mkdtempSync(join(process.cwd(), 'abcd-lexical-close-reentry-'));
const variants = [
  ['sync', false, false],
  ['async', true, false],
  ['writable', true, true],
];

function sourceProbe(suspends, writable) {
  return `const shared = {id: "module"};
export ${suspends ? 'async ' : ''}function probe(items, choose, log) {
  let count = 0;
  const getCount = () => count;
  for (${writable ? 'let' : 'const'} value of items) {
    const get = () => value;
    ${writable ? 'const set = next => value = next;' : ''}
    try {
      count++;
      if (${suspends ? 'await ' : ''}choose(get, getCount, shared${writable ? ', set' : ''})) return value;
    } catch (error) {
      log(error);
      continue;
    }
  }
  return count;
}
`;
}

// Independent executable model for this fixture. A successful property read
// commits to the advance binding before close is called. Both the return path
// and the catch path pop once. Escaped closures retain their original cells.
function arkModel(suspends, writable) {
  return `const moduleEnvironment = {parent: {slot: undefined}, slot: {id: "module"}};
function requireObject(value) {
  if (value === null || (typeof value !== "object" && typeof value !== "function")) throw new TypeError();
  return value;
}
export ${suspends ? 'async ' : ''}function probe(items, choose, log) {
  const method = {parent: moduleEnvironment, slot: 0};
  const getCount = () => method.slot;
  let environment = method;
  const iterator = requireObject(items[Symbol.iterator]());
  let advance = iterator.next;
  for (;;) {
    const result = requireObject(Reflect.apply(advance, iterator, []));
    if (result.done) return environment.slot;
    const iteration = {parent: environment, slot: result.value};
    const get = () => iteration.slot;
    ${writable ? 'const set = next => iteration.slot = next;' : ''}
    environment = iteration;
    try {
      ++environment.parent.slot;
      if (${suspends ? 'await ' : ''}choose(get, getCount, environment.parent.parent.slot${writable ? ', set' : ''})) {
        const value = iteration.slot;
        environment = environment.parent;
        advance = iterator.return;
        if (advance != null) requireObject(Reflect.apply(advance, iterator, []));
        return value;
      }
    } catch (error) {
      log(error);
    }
    environment = environment.parent;
  }
}
`;
}

async function observe(probe, mode, decision, suspends) {
  const marker = {};
  const trace = [];
  const closures = [];
  let step = 0;
  let closeCalls = 0;
  const iterator = {
    next() {
      if (this !== iterator) throw new Error('lost next receiver');
      trace.push(['next', step]);
      return step < 3 ? {value: ++step, done: false} : {done: true};
    },
    get return() {
      trace.push(['get return']);
      if (mode === 'getter') throw marker;
      if (mode === 'absent') return undefined;
      if (mode === 'null') return null;
      return function close() {
        if (this !== iterator) throw new Error('lost return receiver');
        trace.push(['return', ++closeCalls]);
        if (mode === 'call' || (mode === 'call-once' && closeCalls === 1)) throw marker;
        if (mode === 'primitive' || (mode === 'primitive-once' && closeCalls === 1)) return 17;
        return {done: true};
      };
    },
  };
  const items = {[Symbol.iterator]() { return iterator; }};
  function choose(get, count, scope, set) {
    const value = get();
    const scopeLabel = Number.isNaN(scope) ? 'NaN' : (scope && scope.id) || 'no id';
    trace.push(['choose', value, count(), scopeLabel]);
    if (set) set(value + 20);
    if (closures.length && closures[0].set) closures[0].set(99);
    closures.push({get, set});
    if (decision === 'reject' && value === 1) {
      if (suspends) return Promise.reject(marker);
      throw marker;
    }
    const stop = decision === 'stop' && value === 1;
    return suspends ? Promise.resolve(stop) : stop;
  }
  const label = error => error === marker ? 'marker' : error.name;
  let result;
  try {
    result = await probe(items, choose, error => trace.push(['caught', label(error)]));
    result = ['return', Number.isNaN(result) ? 'NaN' : result];
  } catch (error) {
    result = ['throw', label(error)];
  }
  return {mode, decision, result, trace, retained: closures.map(entry => entry.get())};
}

async function samples(probe, suspends) {
  const results = [];
  // Getter failure comes last so we can observe persistence of the corrupted
  // module cell in the subsequent invocations.
  for (const mode of ['ok', 'absent', 'null', 'call', 'primitive', 'call-once', 'primitive-once', 'getter']) {
    for (const decision of ['stop', 'continue', 'reject']) {
      results.push(await observe(probe, mode, decision, suspends));
    }
  }
  return results;
}

const load = source => import('data:text/javascript,' + encodeURIComponent(source));
function conditionalBinding(record, label) {
  assert.equal(record.source_status, 5, label);
  assert.equal(record.source_approximate, true, label);
  assert.equal(record.source_complete, false, label);
  assert.equal(record.executable, false, label);
  assert.ok(record.approximate_source, label);
  assert.equal(record.source, undefined, label);
  assert.equal(record.source_omitted_members, undefined, label);
  assert.equal(record.source_conditional_bindings.length, 1, label);
  const [binding] = record.source_conditional_bindings;
  const arrivals = binding.frame_close_arrivals;
  assert.deepEqual(arrivals.map(({kind}) => kind).sort(),
    ['close_failure', 'close_failure', 'non_throwing_comparison'], label);
  assert.equal(new Set(arrivals.map(({source, successor}) => `${source}/${successor}`)).size, arrivals.length, label);
  assert.ok(binding.frame_binding_candidates > 0, label);
  assert.ok(Number.isInteger(binding.frame_entry_access_pc), label);
  assert.equal(binding.frame_capture_ancestry_required, false, label);
  return binding;
}
function compile(input, output, api, level) {
  execFileSync(compiler, ['--module', '--merge-abc', '--extension=js',
    `--target-api-version=${api}`, `--opt-level=${level}`, `--output=${output}`, input]);
}

async function checkFixedCloseFrames() {
  let cases = 0;
  for (const suspends of [false, true]) for (const abrupt of ['break;', 'return item;']) {
    for (const readsReceiver of [true, false]) {
      const source = `export class Fixture {
        ${suspends ? 'async ' : ''}probe(items, decide, log) {
          const receiver = () => this;
          const root = () => items;
          try {
            for (const item of items) {
              const read = () => item;
              if (${suspends ? 'await ' : ''}decide(read, receiver, root)) { ${abrupt} }
            }
          } catch (error) {
            return ${readsReceiver ? 'this.log(items, error)' : 'log(error)'};
          }
          return receiver().finish(root());
        }
        intact(value) { return value + 1; }
      }`;
      for (const level of [0, 1, 2]) {
        const label = `fixed-close-${suspends}-${abrupt.startsWith('break')}-${readsReceiver}-O${level}`;
        const input = join(directory, label + '.js'), output = join(directory, label), binary = output + '.abc';
        writeFileSync(input, source);
        compile(input, binary, 18, level);
        execFileSync(structure, [binary, output, '--debug-artifacts', '--workers', '8']);
        const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
        const record = manifest.records.find(row => row.source_status !== 2);
        if (readsReceiver) {
          assert.equal(record.source_status, 5, label);
          const [binding] = record.source_conditional_bindings;
          assert.ok(binding.frame_entry_access_pc > binding.pc, label);
          assert.deepEqual(binding.frame_close_arrivals.map(({kind}) => kind).sort(),
            ['close_failure', 'close_failure', 'non_throwing_comparison'], label);
          const draft = readFileSync(join(output, record.approximate_source), 'utf8');
          assert.equal(binding.approximation_read_pc, binding.frame_entry_access_pc, label);
          assert.match(draft, /APPROXIMATE/);
          const {Fixture} = await load(draft);
          assert.equal(new Fixture().intact(4), 5, label);
          if (!suspends && abrupt === 'break;') {
            const hosted = output + '-host';
            const strict = spawnSync(structure, [binary, hosted, '--debug-artifacts', '--workers', '8', '--require-complete',
              '--host-iterator-bindings', 'arkGetIterator', 'arkCheckObject', 'arkCallReceiver'], {encoding: 'utf8'});
            assert.equal(strict.status, 3, strict.stderr);
            const hostedManifest = JSON.parse(readFileSync(join(hosted, 'manifest.json'), 'utf8'));
            const hostedRecord = hostedManifest.records.find(row => row.entity === record.entity);
            const hostedBinding = conditionalBinding(hostedRecord, label + ' hosted');
            assert.equal(hostedBinding.frame_entry_access_pc, binding.frame_entry_access_pc, label);
          }
        } else {
          assert.equal(record.source_status, 0, label);
          assert.equal(record.source_conditional_bindings, undefined, label);
          const {Fixture} = await load(readFileSync(join(output, record.source), 'utf8'));
          const marker = {}, item = {};
          const original = (await load(source)).Fixture;
          const observeUncapturedCatch = async Class => {
            const events = [];
            const items = {[Symbol.iterator]() { return {
              next() { events.push('next'); return {value: item, done: false}; },
              get return() { events.push('close'); throw marker; },
            }; }};
            const value = await new Class().probe(items, read => {
              assert.equal(read(), item, label);
              events.push('decide');
              return true;
            }, error => {
              assert.equal(error, marker, label);
              events.push('caught');
              return 23;
            });
            return {events, value};
          };
          assert.deepEqual(await observeUncapturedCatch(Fixture), await observeUncapturedCatch(original), label);
        }
        ++cases;
      }
    }
  }
  return cases;
}

async function checkClassEntryFrames() {
  async function run(receiver, close, decision) {
    const events = [];
    const saved = [];
    const marker = new Error('fixture');
    let position = 0;
    const iterator = {
      next() {
        assert.equal(this, iterator);
        events.push('next');
        return ++position > 2 ? {done: true} : {value: position, done: false};
      },
      get return() {
        events.push('get return');
        if (close === 'getter') throw marker;
        if (close === 'absent') return undefined;
        return function () {
          assert.equal(this, iterator);
          events.push('return');
          if (close === 'call') throw marker;
          return close === 'primitive' ? 1 : {done: true};
        };
      },
    };
    const items = {[Symbol.iterator]() { return iterator; }};
    const result = await receiver.probe(items, (read, outer, base) => {
      saved.push(read);
      events.push([read(), outer.num, base.num]);
      if (decision === 'throw') throw marker;
      return decision === 'stop';
    }, error => events.push(['catch', error === marker ? 'marker' : error.name]));
    return {result, events, saved: saved.map(read => read())};
  }

  let cases = 0;
  for (const nested of [false, true]) for (const staticMethod of [false, true]) {
    for (const suspends of [false, true]) for (const abrupt of ['return 5;', 'break;']) {
      for (const level of [0, 1, 2]) {
        const method = `${staticMethod ? 'static ' : ''}${suspends ? 'async ' : ''}probe(items, decide, log) {
          try {
            for (const item of items) {
              const read = () => item;
              if (${suspends ? 'await ' : ''}decide(read, outer, base)) { ${abrupt} }
            }
          } catch (error) {
            log(error);
            return 13;
          }
          return 17;
        }`;
        const source = 'const base = {num: 3};\n' + (nested ?
          `export let Fixture; { const outer = {num: 2}; Fixture = class Fixture { ${method} }; }` :
          `const outer = {num: 2}; export class Fixture { ${method} }`);
        const label = `class-entry-${nested}-${staticMethod}-${suspends}-${abrupt.startsWith('break')}-O${level}`;
        const input = join(directory, label + '.js'), output = join(directory, label), binary = output + '.abc';
        writeFileSync(input, source);
        compile(input, binary, 18, level);
        execFileSync(structure, [binary, output, '--debug-artifacts', '--workers', '8']);
        const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
        const record = manifest.records.find(row => row.source_status !== 2);
        assert.equal(record.source_status, 0, label);
        assert.equal(record.source_conditional_bindings, undefined, label);
        const Original = (await load(source)).Fixture;
        const Recovered = (await load(readFileSync(join(output, record.source), 'utf8'))).Fixture;
        const original = staticMethod ? Original : new Original();
        const recovered = staticMethod ? Recovered : new Recovered();
        for (const close of ['ok', 'absent', 'getter', 'call', 'primitive']) {
          for (const decision of ['stop', 'continue', 'throw']) {
            assert.deepEqual(await run(recovered, close, decision), await run(original, close, decision),
              `${label}/${close}/${decision}`);
            ++cases;
          }
        }
      }
    }
  }
  return cases;
}

try {
  const fixedCloseFrames = await checkFixedCloseFrames();
  const classEntryFrames = await checkClassEntryFrames();
  if (semantic) {
    // Suspension and a module capture need the same contextual inspection
    // even when neither the source nor the record contains an iterator.
    const input = join(directory, 'contextual-async.js');
    writeFileSync(input, `
const captured = value => value + 7;
export class Fixture {
  static async calculate(value) {
    try { return await captured(value); }
    catch (error) { return String(error); }
  }
}
`);
    for (const api of [12, 18]) for (const level of [0, 1, 2]) {
      const output = join(directory, `contextual-async-${api}-${level}`);
      const binary = output + '.abc';
      compile(input, binary, api, level);
      execFileSync(structure, [binary, output, '--value-source', '--workers', '8']);
      const manifest = JSON.parse(readFileSync(join(output, 'manifest.json')));
      const record = manifest.records.find(row => row.source_status === 0);
      const metadata = JSON.parse(readFileSync(join(output, record.metadata)));
      const method = metadata.methods.find(row => row.runtime_name === 'calculate').entity;
      const report = JSON.parse(execFileSync(semantic, [binary, String(method), '--function-source']));
      assert.equal(report.source_form, 'record');
      assert.equal(report.record, record.entity);
      assert.equal(report.requested_method, method);
      assert.equal(report.source_complete, true);
      assert.equal(report.source, readFileSync(join(output, record.source), 'utf8'));
      const {positions} = JSON.parse(readFileSync(join(output, record.method_positions)));
      assert.deepEqual(report.method_positions, positions.filter(span => span.method === method));
      const {Fixture} = await load(report.source);
      assert.equal(await Fixture.calculate(5), 12);
    }
  }

  let nativeComparisons = 0;
  let partialClasses = 0;
  let retainedComparisons = 0;
  let compiledDrafts = 0;
  for (const [name, suspends, writable] of variants) {
    const source = sourceProbe(suspends, writable);
    const modelSource = arkModel(suspends, writable);
    const {probe: model} = await load(modelSource);
    const expected = await samples(model, suspends);
    const {probe: nativeJs} = await load(source);
    const js = await samples(nativeJs, suspends);
    const where = (mode, decision) => expected.findIndex(row => row.mode === mode && row.decision === decision);
    const getter = where('getter', 'stop');
    assert.deepEqual(expected[getter].result, ['return', 'NaN']);
    assert.deepEqual(js[getter].result, ['throw', 'marker']);
    assert.deepEqual(expected[getter].trace.filter(event => event[0] === 'choose'), [
      ['choose', 1, 1, 'module'], ['choose', 2, 1, 'no id'], ['choose', 3, 1, 'no id'],
    ]);
    assert.equal(expected[getter + 1].trace.find(event => event[0] === 'choose').at(-1), 'NaN');
    assert.deepEqual(expected[where('call-once', 'stop')].trace.slice(-3),
      [['return', 1], ['caught', 'marker'], ['return', 2]]);
    assert.deepEqual(expected[where('primitive-once', 'stop')].trace.slice(-3),
      [['return', 1], ['caught', 'TypeError'], ['return', 2]]);
    assert.deepEqual(expected[getter].retained, writable ? [99, 22, 23] : [1, 2, 3]);

    const missingPop = (await load(modelSource.replace(
      '        environment = environment.parent;\n', ''))).probe;
    assert.deepEqual((await observe(missingPop, 'getter', 'stop', suspends)).result, ['return', 3]);
    const keepNext = (await load(modelSource.replace(
      'advance = iterator.return;\n        if (advance != null) requireObject(Reflect.apply(advance, iterator, []));',
      'const close = iterator.return;\n        if (close != null) requireObject(Reflect.apply(close, iterator, []));'))).probe;
    assert.notDeepEqual((await observe(keepNext, 'call-once', 'stop', suspends)).trace,
      expected[where('call-once', 'stop')].trace);
    if (writable) {
      const byValue = (await load(modelSource.replace('const get = () => iteration.slot;',
        'const captured = iteration.slot; const get = () => captured;'))).probe;
      assert.notDeepEqual((await observe(byValue, 'getter', 'stop', suspends)).retained, expected[getter].retained);
    }

    const input = join(directory, name + '.js');
    writeFileSync(input, source);
    const classInput = join(directory, name + '-class.js');
    writeFileSync(classInput, source.replace(`export ${suspends ? 'async ' : ''}function probe`,
      `export class Fixture {\nstatic ${suspends ? 'async ' : ''}probe`) +
      'static intact(value) { return value + 1; }\n}\n');
    const nativeInput = join(directory, name + '-native.js');
    if (ark) writeFileSync(nativeInput, source + observe.toString() + '\n' + samples.toString() +
      `\nsamples(probe, ${suspends}).then(result => print(JSON.stringify(result)));\n`);
    for (const api of [12, 18]) for (const level of [0, 1, 2]) {
      const label = `${name}-API${api}-O${level}`;
      const output = join(directory, label);
      compile(input, output + '.abc', api, level);
      execFileSync(structure, [output + '.abc', output, '--value-source', '--workers', '8']);
      const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = manifest.records.find(row => row.source_status !== 2);
      const functionBinding = conditionalBinding(record, label);
      const functionDraft = readFileSync(join(output, record.approximate_source), 'utf8');
      assert.match(functionDraft, /APPROXIMATE/);
      const {probe} = await load(functionDraft);
      assert.equal(typeof probe, 'function', label);

      const partial = output + '-class';
      compile(classInput, partial + '.abc', api, level);
      execFileSync(structure, [partial + '.abc', partial, '--value-source', '--workers', '8']);
      const classManifest = JSON.parse(readFileSync(join(partial, 'manifest.json'), 'utf8'));
      const classRecord = classManifest.records.find(row => row.source_status !== 2);
      const binding = conditionalBinding(classRecord, `${label} class`);
      assert.deepEqual(binding.frame_close_arrivals, functionBinding.frame_close_arrivals, label);
      const draft = readFileSync(join(partial, classRecord.approximate_source), 'utf8');
      assert.match(draft, /APPROXIMATE/);
      assert.match(draft, /static intact\(/);
      assert.match(draft, /static (?:async )?probe\(/);
      const {positions} = JSON.parse(readFileSync(join(partial, classRecord.method_positions)));
      assert.ok(positions.length, label);
      assert.ok(positions.some(({method}) => method === binding.method), label);
      const bytes = Buffer.from(draft);
      assert.ok(positions.some(({begin, end}) => bytes.subarray(begin[0], end[0]).toString().includes(' + 1')), label);
      const {Fixture} = await load(draft);
      for (const value of [-3, 0, 7, 'a']) assert.equal(Fixture.intact(value), value + 1, label);
      assert.equal(typeof Fixture.probe, 'function', label);
      ++partialClasses;

      // These paths never reach the unproved physical-frame transition.
      for (const {mode, decision, ...reference} of expected) {
        if (mode === 'getter' || (decision === 'stop' && !['ok', 'absent', 'null'].includes(mode))) continue;
        for (const recovered of [probe, Fixture.probe]) {
          assert.deepEqual(await observe(recovered, mode, decision, suspends),
            {mode, decision, ...reference}, `${label}/${mode}/${decision}`);
          ++retainedComparisons;
        }
      }


      if (semantic) {
        const methodInspection = spawnSync(semantic, [partial + '.abc',
          String(binding.method), '--function-source'], {encoding: 'utf8'});
        assert.ifError(methodInspection.error);
        assert.equal(methodInspection.status, 0, `${label} ${methodInspection.stderr}`);
        const methodReport = JSON.parse(methodInspection.stdout);
        assert.equal(methodReport.source_complete, false, label);
        assert.equal(methodReport.source_approximate, true, label);
        assert.match(methodReport.source, /APPROXIMATE/);
        assert.equal(methodReport.source_form, "record", label);
        assert.equal(methodReport.requested_method, binding.method, label);

        const inspection = spawnSync(semantic, [partial + '.abc',
          String(binding.method), '--record-source-draft'], {encoding: 'utf8'});
        assert.equal(inspection.status, 1, `${label} ${inspection.stderr}`);
        const report = JSON.parse(inspection.stdout);
        assert.equal(report.source_complete, false, label);
        assert.equal(report.executable, false, label);
        assert.equal(report.source, undefined, label);
        assert.deepEqual(report.draft_publication_pending, ['native-lexical-frames'], label);
        assert.equal(report.source_omitted_members, undefined, label);
        assert.match(report.draft_source, /static (?:async )?probe\(/, label);
        assert.match(report.draft_source, /static intact\(/, label);
        assert.match(report.draft_source, /\bfor\s*\([^\n]*\bof\b/, label);
        const candidateBytes = Buffer.from(report.draft_source);
        assert.ok(report.draft_method_positions.every(({method}) =>
          method === binding.method), label);
        assert.ok(report.draft_method_positions.some(({begin, end}) =>
          candidateBytes.subarray(begin[0], end[0]).toString().includes('for (')), label);
        const candidate = output + '-draft.js';
        writeFileSync(candidate, report.draft_source);
        compile(candidate, output + '-draft.abc', api, level);
        ++compiledDrafts;
      }

      if (ark) {
        const moduleName = label + '-native';
        const binary = join(directory, moduleName + '.abc');
        compile(nativeInput, binary, api, level);
        const traces = execFileSync(ark, [binary, moduleName], {encoding: 'utf8'})
          .split('\n').find(line => line.startsWith('[{"mode":'));
        assert.ok(traces, label);
        assert.deepEqual(JSON.parse(traces), expected, label);
        nativeComparisons += expected.length;
      }
    }
  }
  console.log(JSON.stringify({partialFunctions: 12, partialClasses, retainedComparisons,
    compiledDrafts, nativeComparisons, fixedCloseFrames, classEntryFrames}));
} finally {
  rmSync(directory, {recursive: true, force: true});
}
