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
  let a = 1, b = 0;
  for (const byte of bytes.subarray(12)) {
    a = (a + byte) % 65521;
    b = (b + a) % 65521;
  }
  bytes.writeUInt32LE((b * 65536) + a, 8);
  return bytes;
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

const directory = mkdtempSync(join(build, 'captured-slot-prefix-'));
let retained = 0, gaps = 0;
try {
  for (const [name, body, partial, canReturn] of variants) {
    const original = source(body);
    const ref = await load(original);
    for (const opt of [0, 2]) {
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
  assert.equal(retained, 68);
  assert.equal(gaps, 8);
  console.log(`${retained} retained traces, ${gaps} gap prefixes and two crossed-edge rejections`);
} finally {
  rmSync(directory, {recursive:true, force:true});
}
