// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const [engine, compiler, disassembler, build] = process.argv.slice(2);
const cut = 'hooks.beforeGap(state); return hooks.unavailable(state);';
const variants = [
  ['linear', cut, true, false],
  ['early-return', 'if (!flag) return hooks.good(state); ' + cut, true, true],
  ['skip-cut', 'if (flag) { ' + cut + ' } return hooks.good(state);', false, true],
];
const source = body => `
export function open(hooks) {
  const before = function before() { return hooks.read(state); };
  const candidate = function candidate(flag) { ${body} };
  let state = hooks.initialize(before);
  const after = function after(value) { state = value; return hooks.read(state); };
  const consumer = function consumer(flag) {
    hooks.beforeCall(state);
    const result = candidate(flag);
    return hooks.afterCall(result);
  };
  return { before, after, consumer };
}`;
const load = async text => (await import('data:text/javascript;base64,' + Buffer.from(text).toString('base64'))).open;

function checkGapPosition(directory, record, expected) {
  const source = readFileSync(join(directory, record.incomplete_source ?? record.approximate_source ?? record.source));
  const {positions} = JSON.parse(readFileSync(join(directory, record.method_positions), 'utf8'));
  const gaps = positions.filter(position => position.origin_kind === 'recovery_gap');
  assert.equal(gaps.length, expected);
  for (const {pc, begin, end} of gaps) {
    const comment = source.subarray(begin[0], end[0]).toString();
    assert.match(comment, new RegExp(`^/\\* UNRECOVERED: unresolved binding; PC ${pc}(?:\\.\\.\\d+)? \\*/$`));
    assert.ok(!positions.some(position => position.origin_kind === 'instruction' &&
      position.begin[0] === begin[0] && position.end[0] === end[0]));
  }
  return gaps;
}

function reseal(bytes) {
  let a = 1, b = 0;
  for (const byte of bytes.subarray(12)) {
    a = (a + byte) % 65521;
    b = (b + a) % 65521;
  }
  bytes.writeUInt32LE((b * 65536) + a, 8);
  return bytes;
}

function replaceCapturedSlot(input, listing) {
  const method = /^\.function [^\n]*#candidate\([^\n]+\n([\s\S]*?)^}/m.exec(listing);
  assert.ok(method);
  const getter = method[1].indexOf('"unavailable"');
  assert.notEqual(getter, -1);
  const match = /\bldlexvar 0x0, 0x1[^\n]*offset: 0x([0-9a-f]+)/.exec(method[1].slice(getter));
  assert.ok(match);
  const offset = Number.parseInt(match[1], 16);
  const bytes = Buffer.from(input);
  assert.deepEqual([...bytes.subarray(offset, offset + 2)], [0x3c, 0x10]);
  // Change only the slot of this capture in the temporary fixture. The
  // declaring frame has three slots in both compiler modes.
  bytes[offset + 1] = 0xf0;
  return reseal(bytes);
}

function observe(open, flag, change, fail) {
  const traces = [], thrown = {}, initial = {}, changed = {};
  const identity = value => {
    if (value === initial) return 'initial';
    if (value === changed) return 'changed';
    if (value === thrown) return 'injected error';
    assert.equal(value, undefined);
    return 'undefined';
  };
  function event(name, ...args) {
    traces.push([name, ...args.map(identity)]);
    if (name === fail) throw thrown;
  }
  const hooks = {
    initialize(before) {
      assert.equal(this, hooks);
      event('initialize');
      assert.throws(before, ReferenceError);
      event('early TDZ');
      return initial;
    },
  };
  for (const name of ['read', 'beforeCall', 'beforeGap', 'unavailable', 'good', 'afterCall']) {
    Object.defineProperty(hooks, name, {get() {
      event('get ' + name);
      return function(value) { assert.equal(this, hooks); event(name, value); return value; };
    }});
  }
  const family = open(hooks);
  if (change) assert.equal(family.after(changed), changed);
  assert.equal(family.before(), change ? changed : initial);
  try { event('return', family.consumer(flag)); }
  catch (error) { assert.equal(error, thrown); event('throw', error); }
  return traces;
}

const phasedSource = `export function open(primary, value) {
  const echo = () => primary;
  function probe(bound, items, log) {
    try {
      for (let i = 0; i < bound;) { log.save(() => i); log.work(true); break; }
      log.work(false);
      return "safe";
    } catch (error) {
      log.effect(error);
      return log.finish(value);
    }
  }
  return { echo, probe };
}`;

function keepNestedFrame(input, listing, readSlot) {
  const method = /^\.function [^\n]*#probe\([^\n]+\n([\s\S]*?)^}/m.exec(listing);
  assert.ok(method);
  const finish = method[1].indexOf('"finish"');
  assert.notEqual(finish, -1);
  assert.match(method[1].slice(finish), new RegExp(`\\bldlexvar 0x0, 0x${readSlot}\\b`));
  const handler = /^handler_begin_label_0_0:\n((?:\t[^\n]*\n)+)/m.exec(method[1]);
  assert.ok(handler);
  assert.match(handler[1], /\bthrow\b/);
  const pop = /\bpoplexenv[^\n]*offset: 0x([0-9a-f]+)/.exec(handler[1]);
  assert.ok(pop);
  const offset = Number.parseInt(pop[1], 16);
  const bytes = Buffer.from(input);
  assert.equal(bytes[offset], 0x69);
  // Keep the logical control and instructions of the compiled fixture.
  // Only this exceptional arrival retains the one-slot frame.
  bytes[offset] = 0xd5;
  return reseal(bytes);
}

function observePhased(open, bound, thrownAt, stopAt) {
  const events = [], saved = [], captured = [], original = {}, injected = {}, primary = {}, value = {}, changed = {};
  const label = input => input === original ? 'original' : input === changed ? 'changed' : input === primary ? 'primary' : input;
  function visit(name, ...args) {
    events.push([name, ...args.map(label)]);
    if (thrownAt === name) throw original;
    if (stopAt === name) throw injected;
  }
  const hooks = {
    save(fn) { assert.equal(this, hooks); saved.push(fn); visit('save'); },
    work(inside) { assert.equal(this, hooks); visit(inside ? 'inner' : 'outer'); },
    effect(error) { assert.equal(this, hooks); visit('catch', error); },
    update() { assert.equal(this, hooks); visit('update'); return changed; },
    capture(fn) { assert.equal(this, hooks); visit('capture'); captured.push(fn); },
    get finish() {
      assert.equal(this, hooks);
      visit('get finish');
      return function(result) { assert.equal(this, hooks); assert.equal(result, value); visit('finish'); return 29; };
    },
  };
  const {echo, probe} = open(primary, value);
  assert.equal(echo(), primary);
  try { events.push(['result', probe(bound, [], hooks)]); }
  catch (error) { assert.equal(error, injected); events.push(['threw']); }
  assert.deepEqual(saved.map(fn => fn()), bound === 0 ? [] : [0]);
  events.push(['outer binding', label(echo()), ...captured.map(fn => label(fn()))]);
  return events;
}

async function checkPhasedCaptureGap(directory, variant = 'plain') {
  const carried = variant === 'carried' || variant === 'combined';
  const defaults = variant === 'default' || variant === 'combined';
  const inRange = variant === 'write-in-range';
  const writes = variant === 'write' || variant === 'write-capture' || inRange;
  const captures = variant === 'capture' || variant === 'write-capture';
  let source = carried ? phasedSource.replace('return { echo, probe };', `
    function carry(bound, log) {
      for (let i = 0; i < bound; ++i) log.save(() => i);
    }
    return { echo, probe, carry };`) : phasedSource;
  if (defaults) source = source.replace('probe(bound,', 'probe(bound = 1,');
  if (writes || captures) source = source.replace('log.effect(error);', `log.effect(error);
      ${writes ? 'primary = log.update();' : ''}
      ${captures ? 'log.capture(() => primary);' : ''}`);
  if (inRange) source = source.replace('log.finish(value)', 'log.finish(primary)')
    .replace('return { echo, probe };', 'return { echo, probe, echoValue: () => value };');
  const original = await load(source);
  const input = join(directory, 'phased-frame-' + variant + '.js');
  writeFileSync(input, source);
  let retained = 0, gaps = 0;
  for (const opt of [0, 1, 2]) {
    const stem = join(directory, 'phased-frame-' + variant + '-O' + opt);
    const abc = stem + '.abc', listing = stem + '.pa', edited = stem + '-missing-pop.abc';
    execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=24',
      '--record-name=phased-frame', '--opt-level=' + opt, '--output=' + abc, input]);
    execFileSync(disassembler, ['--verbose', abc, listing]);
    if (opt === 2) {
      const control = stem + '-control';
      execFileSync(engine, [abc, control, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(control, 'manifest.json'), 'utf8'));
      const full = records.find(record => record.source_status !== 2);
      assert.equal(full.source_status, 0, JSON.stringify(full.source_failure));
      assert.doesNotMatch(readFileSync(join(control, full.source), 'utf8'), /UNRECOVERED/);
      assert.equal(full.source_capture_slot_gaps, undefined);
      checkGapPosition(control, full, 0);
    }
    writeFileSync(edited, keepNestedFrame(readFileSync(abc), readFileSync(listing, 'utf8'), inRange ? 0 : 1));
    const output = stem + '-draft';
    execFileSync(engine, [edited, output, '--workers', '8', '--debug-artifacts']);
    const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
    const draft = records.find(record => record.source_status !== 2);
    if (inRange) {
      assert.equal(draft.source_status, 3, 'a selected write alone cannot authorize the capacity approximation');
      assert.ok(draft.source_failure.causes.some(cause =>
        cause.domain === 'abcd::analysis::EnvironmentRenewalError' && cause.value === 9));
      continue;
    }
    assert.equal(draft.source_status, 5, JSON.stringify(draft.source_failure));
    assert.equal(draft.source_complete, false);
    assert.equal(draft.source_approximate, true);
    checkGapPosition(output, draft, 0);
    assert.equal(draft.source_conditional_bindings.length, 1);
    const [condition] = draft.source_conditional_bindings;
    const range = condition.frame_slot_range;
    assert.equal(condition.approximation, 'ordinary-lexical-bindings');
    if (writes || captures) assert.equal(condition.approximation_join_pc, condition.pc);
    else assert.equal(range.pc, condition.approximation_read_pc);
    assert.equal(range.creator, condition.method);
    assert.equal(range.slot, 1);
    assert.equal(range.slots, 1);
    assert.ok(range.creation_pc < range.pc);
    const text = readFileSync(join(output, draft.approximate_source), 'utf8');
    assert.match(text, /APPROXIMATE/);
    if (writes || captures) {
      assert.match(text, new RegExp(`frame join at input PC ${condition.pc}\\. A read at input PC ${range.pc} exceeds`));
    }
    assert.doesNotMatch(text, /UNRECOVERED/);
    assert.match(text, /\.finish\(/);
    const recovered = await load(text);
    assert.equal(recovered({}, {}).probe.length, original({}, {}).probe.length);
    if (carried) {
      const saved = [];
      recovered({}, {}).carry(3, {save(fn) { saved.push(fn); }});
      assert.deepEqual(saved.map(fn => fn()), [0, 1, 2]);
    }
    for (const bound of defaults ? [0, 1, undefined] : [0, 1]) {
      assert.deepEqual(observePhased(recovered, bound), observePhased(original, bound));
      ++retained;
      for (const thrownAt of bound || (defaults && bound === undefined) ? ['inner', 'outer'] : ['outer']) {
        const stops = ['catch', 'get finish'];
        if (writes) stops.push('update');
        if (captures) stops.push('capture');
        for (const stopAt of stops) {
          assert.deepEqual(observePhased(recovered, bound, thrownAt, stopAt),
            observePhased(original, bound, thrownAt, stopAt));
          ++retained;
        }
        const expected = observePhased(original, bound, thrownAt);
        const actual = observePhased(recovered, bound, thrownAt);
        assert.deepEqual(actual, expected);
        ++gaps;
      }
    }
  }
  if (inRange) return {retained, gaps};
  assert.equal(retained, (defaults ? 39 : 24) + 9 * (Number(writes) + Number(captures)));
  assert.equal(gaps, defaults ? 15 : 9);
  return {retained, gaps};
}

async function checkModuleClassSlots(directory) {
  const loadClass = async text => (await import('data:text/javascript,' + encodeURIComponent(text))).Runner;
  function observe(Runner, bound, throws, failUpdate = false) {
    const events = [], saved = [], error = {};
    let bindings;
    const log = {
      seed(...readers) { bindings = readers; },
      save(read) { saved.push(read); },
      work(inner) { events.push(inner); if (throws === inner) throw error; },
      effect(value) { assert.equal(value, error); events.push('caught'); },
      update() { events.push('write'); if (failUpdate) throw error; return 37; },
      finish(value) { events.push(value); return value; },
    };
    try { events.push(new Runner().probe(bound, log)); }
    catch (thrown) { assert.equal(thrown, error); events.push('thrown'); }
    return [events, bindings.map(read => read()), saved.map(read => read())];
  }
  let comparisons = 0;
  for (const inRange of [false, true]) {
    const code = `export class Runner {
      probe(bound, log) {
        let primary = 11;
        let value = 23;
        log.seed(() => primary, () => value);
        try {
          for (let i = 0; i < bound;) { log.save(() => i); log.work(true); break; }
          log.work(false);
          return "safe";
        } catch (error) {
          log.effect(error);
          primary = log.update();
          return log.finish(${inRange ? 'primary' : 'value'});
        }
      }
    }`;
    const original = await loadClass(code);
    for (const opt of [0, 1, 2]) {
      const stem = join(directory, `module-class-${Number(inRange)}-O${opt}`);
      const js = stem + '.js', abc = stem + '.abc', listing = stem + '.pa';
      const edited = stem + '-retained-frame.abc', out = stem + '-draft';
      writeFileSync(js, code);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=24',
        '--record-name=module-class', '--opt-level=' + opt, '--output=' + abc, js]);
      execFileSync(disassembler, ['--verbose', abc, listing]);
      const exportRecord = (input, destination) => {
        execFileSync(engine, [input, destination, '--workers', '8', '--debug-artifacts']);
        const {records} = JSON.parse(readFileSync(join(destination, 'manifest.json'), 'utf8'));
        return records.find(item => item.source_status !== 2);
      };
      assert.equal(exportRecord(abc, stem + '-control').source_status, 0);
      writeFileSync(edited, keepNestedFrame(readFileSync(abc), readFileSync(listing, 'utf8'), inRange ? 0 : 1));
      const record = exportRecord(edited, out);
      if (inRange) {
        assert.equal(record.source_status, 4);
        assert.equal(record.source_approximate, undefined);
        assert.equal(record.source_omitted_members.length, 1);
        continue;
      }
      assert.equal(record.source_status, 5, JSON.stringify(record.source_omitted_members));
      const [selection] = record.source_conditional_bindings;
      assert.equal(selection.approximation_join_pc, selection.pc);
      assert.equal(selection.frame_slot_range.slot, 1);
      assert.equal(selection.frame_slot_range.slots, 1);
      assert.equal(selection.frame_slot_range.creator, selection.method);
      const recovered = await loadClass(readFileSync(join(out, record.approximate_source), 'utf8'));
      for (const bound of [0, 1]) for (const throws of [null, false, ...(bound ? [true] : [])])
        for (const failUpdate of [false, true]) {
          assert.deepEqual(observe(recovered, bound, throws, failUpdate), observe(original, bound, throws, failUpdate));
          ++comparisons;
        }
    }
  }
  assert.equal(comparisons, 30);
}

const directory = mkdtempSync(join(build, 'captured-slot-prefix-'));
let retained = 0, gaps = 0;
try {
  for (const [name, body, partial, canReturn] of variants) {
    const original = source(body);
    const ref = await load(original);
    for (const opt of [0, 1, 2]) {
      const pattern = join(directory, name + '-O' + opt);
      const js = pattern + '.js', abc = pattern + '.abc', listing = pattern + '.pa';
      const edited = pattern + '-absent-slot.abc';
      writeFileSync(js, original);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=24',
        '--record-name=' + name, '--opt-level=' + opt, '--output=' + abc, js]);
      execFileSync(disassembler, ['--verbose', abc, listing]);
      writeFileSync(edited, replaceCapturedSlot(readFileSync(abc), readFileSync(listing, 'utf8')));
      const exportRecord = (input, out) => {
        execFileSync(engine, [input, out, '--workers', '8', '--debug-artifacts']);
        const {records} = JSON.parse(readFileSync(join(out, 'manifest.json'), 'utf8'));
        return records.find(row => row.source_status !== 2);
      };
      const full = exportRecord(abc, pattern + '-full');
      assert.equal(full.source_status, 0, JSON.stringify(full.source_failure));
      const draft = exportRecord(edited, pattern + '-draft');
      assert.equal(draft.source_status, partial ? 4 : 3, JSON.stringify(draft.source_failure));
      if (!partial) {
        assert.equal(draft.source_failure.capture.slot, 15);
        assert.ok(draft.source_failure.causes.some(cause => cause.domain.endsWith('::ScopeError') && cause.value === 6));
        continue;
      }
      checkGapPosition(pattern + '-draft', draft, 1);
      const text = readFileSync(join(pattern + '-draft', draft.incomplete_source), 'utf8');
      assert.match(text, /beforeGap[^\n]*\n[^\n]*\.unavailable;\n\s*\/\* UNRECOVERED: unresolved binding; PC \d+\.\.\d+ \*\//);
      assert.match(text, /INCOMPLETE[^\n]+\{\["consumer"\]: function/);
      assert.doesNotMatch(text, /INCOMPLETE[^\n]+\{\["(?:before|after)"\]: function/);
      const recovered = await load(text);
      for (const change of [false, true]) {
        if (canReturn) {
          for (const fail of ['', 'get beforeCall', 'beforeCall', 'get good', 'good', 'get afterCall', 'afterCall']) {
            assert.deepEqual(observe(recovered, false, change, fail), observe(ref, false, change, fail));
            ++retained;
          }
        }
        for (const fail of ['get beforeCall', 'beforeCall', 'get beforeGap', 'beforeGap', 'get unavailable']) {
          assert.deepEqual(observe(recovered, true, change, fail), observe(ref, true, change, fail));
          ++retained;
        }
        const expected = observe(ref, true, change, '');
        const actual = observe(recovered, true, change, '');
        const throughGetter = events => events.slice(0, events.findIndex(x => x[0] === 'get unavailable') + 1);
        assert.deepEqual(throughGetter(actual), throughGetter(expected));
        assert.notDeepEqual(actual, expected);
        ++gaps;
      }
      if (opt === 2) {
        const native = pattern + '-native';
        execFileSync(engine, [edited, native, '--workers', '8'],
          {env:{...process.env, ABCD_DEBUG_ARTIFACTS:'0'}});
        assert.equal(readFileSync(join(native, name + '.mjs'), 'utf8'), text);
      }
    }
  }
  assert.equal(retained, 102);
  assert.equal(gaps, 12);
  const phased = await checkPhasedCaptureGap(directory);
  const carried = await checkPhasedCaptureGap(directory, 'carried');
  const defaults = await checkPhasedCaptureGap(directory, 'default');
  const combined = await checkPhasedCaptureGap(directory, 'combined');
  const effects = [];
  for (const variant of ['write', 'capture', 'write-capture']) effects.push(await checkPhasedCaptureGap(directory, variant));
  await checkPhasedCaptureGap(directory, 'write-in-range');
  await checkModuleClassSlots(directory);
  for (const result of [phased, carried, defaults, combined, ...effects]) retained += result.retained;
  const tails = [phased, carried, defaults, combined, ...effects].reduce((total, result) => total + result.gaps, 0);
  console.log(`${retained} retained traces, ${tails} approximate tails, ${gaps} unresolved gap prefixes and two crossed-edge rejections`);
} finally {
  rmSync(directory, {recursive:true, force:true});
}
