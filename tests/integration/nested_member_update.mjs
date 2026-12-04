import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [structure, compiler] = process.argv.slice(2);
const root = mkdtempSync(join(process.cwd(), 'abcd-nested-member-update-'));
const cases = {
  selectedSavedBeforeGet: 'export function run(receiver, choose, arm) { const old = receiver.value++; return receiver.action(old, choose() ? arm(1) : arm(0)); }',
  selectedAfterUpdate: 'export function run(receiver, choose, arm) { return receiver.action(receiver.value++, choose() ? arm(1) : arm(0)); }',
  selectedBetweenUpdates: 'export function run(receiver, choose, arm, other) { return receiver.action(receiver.value++, choose() ? arm(1) : arm(0), --other.value); }',
  selectedBeforeUpdate: 'export function run(receiver, choose, arm) { return receiver.action(choose() ? arm(1) : arm(0), ++receiver.value); }',
  capturedBase: `export function run(receiver, branch, report) {
    return async () => {
      try {
        await receiver.before();
        if (branch) receiver.action("value", ++receiver.counter.value);
        receiver.end();
      } catch (error) { report(error); }
    };
  }`,
  captured: 'export function run(receiver) { return async function run(factor) { await receiver.action(++receiver.value * factor); }; }',
  postfix: 'export async function run(receiver, counter, factor) { await receiver.action(counter.value++ * factor); }',
  live: 'export let shared; export function set(v) { shared = v; } export async function run(factor) { await shared.action(++shared.value * factor); }',
  direct: 'export async function run(receiver, counter) { await receiver.action(++counter.value); }',
  catchResult: 'export async function run(receiver, counter, factor, report) { let value = 0; try { return await receiver.action((value = ++counter.value) * factor); } catch (error) { return report(value, error); } }',
};
const inputs = [0, -0, NaN, '4', 3n];
const faults = ['normal', 'callee', 'get', 'convert', 'set', 'invoke', 'reassign'];
let comparisons = 0;

async function observe(module, name, value, fault, branch) {
  const selected = name.startsWith('selected');
  const events = [];
  const error = {fault};
  const event = (kind, ...args) => {
    events.push([kind, ...args]);
    if (fault === kind) throw error;
  };
  const counter = (label, obj) => Object.defineProperty(obj, 'value', {
    get() {
      event('get', label, this === obj);
      return {[Symbol.toPrimitive](hint) { event('convert', hint); return value; }};
    },
    set(v) {
      event('set', label, this === obj, v);
      if (selected) Object.defineProperty(obj, 'action', {value: () => event('replacement')});
    },
  });
  const receiver = counter('original', {});
  const alternate = counter('alternate', {});
  const sink = function (...args) { event('invoke', this === receiver, args); };
  const nested = counter('nested', {});
  Object.defineProperties(receiver, {
    counter: {get() {
      event('base', this === receiver);
      if (fault === 'reassign') Object.defineProperty(receiver, 'action', {
        value: () => event('replacement'), configurable: true,
      });
      return nested;
    }},
    before: {value() { event('before', this === receiver); }},
    end: {value() { event('end', this === receiver); }},
  });
  Object.defineProperty(receiver, 'action', { configurable: true, get() {
    event('callee', this === receiver);
    if (fault === 'reassign' && name === 'live') module.set(alternate);
    return sink;
  }});
  const factor = typeof value === 'bigint' ? 2n : 2;
  const caught = (saved, failure) => { events.push(['catch', saved, failure === error]); return 'caught'; };
  let pending;
  try {
    if (selected) {
      const choose = () => { event('choose'); return branch; };
      const arm = ordinal => { event('arm', ordinal); return ordinal; };
      return {events, outcome: module.run(receiver, choose, arm, alternate)};
    }
    if (name === 'capturedBase') {
      pending = module.run(receiver, branch, failure => events.push(['catch', failure === error]))();
    } else if (name === 'captured') pending = module.run(receiver)(factor);
    else if (name === 'live') { module.set(receiver); pending = module.run(factor); }
    else pending = module.run(receiver, receiver, factor, caught);
  } catch (failure) { return {events, synchronous: failure === error}; }
  assert(pending instanceof Promise);
  try { return {events, outcome: await pending}; }
  catch (failure) { return {events, rejected: failure === error, kind: failure.constructor.name}; }
}

try {
  for (const [name, code] of Object.entries(cases)) {
    const path = join(root, name + '.js');
    writeFileSync(path, code);
    const original = await import('data:text/javascript,' + encodeURIComponent(code));
    for (const level of [0, 2]) {
      const label = `${name}-O${level}`;
      const abc = join(root, label + '.abc');
      const output = join(root, label);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=24',
        `--opt-level=${level}`, `--output=${abc}`, path]);
      execFileSync(structure, [abc, output, '--debug-artifacts', '--workers', '8', '--value-source']);
      const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const records = manifest.records.filter(record => record.source_status !== 2);
      assert.equal(records.length, 1, label);
      const [record] = records;
      if (name === 'selectedSavedBeforeGet' && !record.source_complete) {
        // If the earlier update cannot be materialized, moving it after
        // GetValue would invoke the old action instead of its replacement.
        assert(record.source_failure?.evaluation, label);
        continue;
      }
      if (name === 'catchResult' && !record.source_complete) {
        // The additional assignment has its own result and abrupt exits.
        assert(record.source_failure?.call_reference, label);
        continue;
      }
      assert.equal(record.source_complete, true, label);
      const file = join(output, record.source);
      execFileSync(process.execPath, ['--check', file]);
      const recovered = await import(pathToFileURL(file));
      for (const value of inputs) {
        const selected = name.startsWith('selected');
        const capturedBase = name === 'capturedBase';
        const failures = selected ? [...faults, 'choose', 'arm'] :
          capturedBase ? [...faults, 'before', 'base', 'end'] : faults;
        for (const fault of failures) {
          for (const branch of selected || capturedBase ? [false, true] : [true]) {
            const actual = await observe(recovered, name, value, fault, branch);
            assert.deepEqual(actual, await observe(original, name, value, fault, branch),
              `${label}/${String(value)}/${fault}/${branch}`);
            if (capturedBase && branch && fault === 'normal') {
              const result = typeof value === 'bigint' ? value + 1n : Number(value) + 1;
              assert.deepEqual(actual.events.map(([event]) => event),
                ['before', 'callee', 'base', 'get', 'convert', 'set', 'invoke', 'end']);
              assert.deepEqual(actual.events[6], ['invoke', true, ['value', result]]);
            }
            comparisons++;
          }
        }
      }
    }
  }
} finally {
  rmSync(root, {recursive: true, force: true});
}
console.log(JSON.stringify({comparisons}));
