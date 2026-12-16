// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const [structure, compiler] = process.argv.slice(2);
const directory = mkdtempSync(join(process.cwd(), 'abcd-phi-argument-scope-'));
const selected = (slot, property) =>
  `(a === null || a === void 0 || (${slot} = a.b) === null || ${slot} === void 0 ? void 0 : ${slot}.${property})`;
const first = selected('first', 'c');
const second = `${selected('second', 'd')} || {}`;
const cases = {
  expanded: `return receiver.m(${first}, ${second});`,
  asymmetric: `return receiver.m(${first}, a?.b?.d || {});`,
  three: `return receiver.m(${first}, ${second}, ${selected('third', 'e')});`,
  saved: `const value = ${first}; const result = receiver.m(value, ${second}); return [result, value];`,
};
const load = async source => (await import(`data:text/javascript,${encodeURIComponent(source)}`)).run;

function observe(run, scenario, fault, replace) {
  const events = [];
  const error = new RangeError(fault);
  let reads = 0;
  const step = (site, value) => {
    events.push(site);
    if (site === fault) throw error;
    return value;
  };
  const receiver = {get m() {
    return step('member', function(...values) {
      assert.equal(this, receiver);
      return step('call', values);
    });
  }, fail(caught) {
    assert.equal(caught, error);
    return step('catch', 'caught');
  }};
  const parameter = {get b() {
    const ordinal = ++reads;
    if (replace && ordinal > 1)
      Object.defineProperty(receiver, 'm', {value() { return step('replacement'); }});
    if (scenario === 'early null' && ordinal === 1) return step('b1', null);
    if (scenario === 'later null' && ordinal === 2) return step('b2', null);
    if (scenario === 'later undefined' && ordinal === 3) return step('b3', undefined);
    return step(`b${ordinal}`, {
      get c() { return step(`c${ordinal}`, ordinal); },
      get d() { return step(`d${ordinal}`, scenario === 'falsy' ? 0 : ordinal); },
      get e() { return step(`e${ordinal}`, ordinal); },
    });
  }};
  const value = scenario === 'null' ? null : scenario === 'undefined' ? undefined : parameter;
  return {result: run(receiver, value), events};
}

async function compareSavedBranchInputs() {
  const branches = choice => `const row = input.row;
    let out = null;
    if (row && row.ready) {
      if (table === row.group.owner) { ${choice} }
    }`;
  const assign = `out = table[row.second].value;
    const winner = table[row.first].value;
    if (winner) out = winner;`;
  const eager = `const fallback = table[row.second].value;
    const primary = table[row.first].value;
    out = primary || fallback;`;
  const source = body => `export function run(table, input, hooks) { ${body} }`;
  const body = choice => `if (input.status !== 0) {
      input.point = table[input.id].value;
      ${branches(choice)}
      const display = hooks.display;
      display.send("" + out + (input.row?.amount || ""), hooks.range);
    }
    return hooks.finish(input);`;
  const fixtures = {
    assign: source(body(assign)),
    eager: source(body(eager)),
    lazy: source(body('out = table[row.first].value || table[row.second].value;')),
    observed: source(body(`const fallback = table[row.second].value;
      hooks.observe(fallback);
      const primary = table[row.first].value;
      out = primary || fallback;`)),
    caught: source(`try { ${body(assign)} } catch (error) { return hooks.caught(error); }`),
    member: `export class Collector {
      run(table, input, hooks) {
        this.started = true;
        input.a = this.build();
        input.b = this.build();
        if (this.status.value !== 0) {
          const k = this.options.id;
          input.point = table[k].value;
          ${branches(assign)}
          const pair = this.display.pair;
          input.summary = pair.show("" + out + (input.row?.amount || ""), this.range);
        }
        hooks.finish(input);
      }
    }`,
  };

  function trace(module, shape, selected, fault) {
    const events = [];
    const sentinel = {};
    const event = (site, value) => {
      events.push(site);
      if (site === fault) throw sentinel;
      return value;
    };
    const table = {};
    const primary = {toString() { return event('convert-primary', 'P'); }};
    const fallback = {toString() { return event('convert-fallback', 'F'); }};
    for (const [key, value] of [['initial', 9], ['primary', selected ? primary : 0], ['fallback', fallback]]) {
      Object.defineProperty(table, key, {get() {
        return event(`table-${key}`, {get value() { return event(`value-${key}`, value); }});
      }});
    }
    const row = {
      get ready() { return event('ready', shape !== 'disabled'); },
      get group() { return event('group', {get owner() { return event('owner', shape === 'other' ? {} : table); }}); },
      get first() { return event('key-primary', 'primary'); },
      get second() { return event('key-fallback', 'fallback'); },
      get amount() { return event('amount', 7); },
    };
    const input = {
      get status() { return event('status', shape === 'outside' ? 0 : 1); },
      get id() { return event('initial-key', 'initial'); },
      get row() { return event('row', shape === 'absent' ? null : row); },
      set point(value) { assert.equal(value, 9); event('point'); },
      set summary(value) { events.push(['summary', value]); },
    };
    const send = function(value, limit) {
      assert.equal(this, display);
      events.push(['send-values', value, limit]);
      return event('send-call', value);
    };
    const display = {
      get send() { return event('send-lookup', send); },
      get show() { return event('send-lookup', send); },
    };
    const hooks = {
      get display() { return event('display', display); },
      get range() { return event('range', 10); },
      observe(value) { assert.equal(value, fallback); event('observe'); },
      finish(arg) { assert.equal(arg, input); return event('finish', 23); },
      caught(error) { assert.equal(error, sentinel); return event('caught', 17); },
    };
    const receiver = {
      set started(value) { assert.equal(value, true); event('start'); },
      build() { assert.equal(this, receiver); return event('build', {}); },
      get status() { return {get value() { return input.status; }}; },
      get options() { return {get id() { return input.id; }}; },
      get display() { return {get pair() { return hooks.display; }}; },
      get range() { return hooks.range; },
    };
    try {
      const result = module.Collector ? module.Collector.prototype.run.call(receiver, table, input, hooks)
        : module.run(table, input, hooks);
      return {events, result};
    } catch (error) {
      assert.equal(error, sentinel);
      return {events, threw: true};
    }
  }

  const module = text => import(`data:text/javascript,${encodeURIComponent(text)}`);
  const faults = [undefined, 'ready', 'owner', 'key-fallback', 'value-fallback', 'observe', 'key-primary',
    'value-primary', 'send-lookup', 'convert-primary', 'convert-fallback', 'amount', 'send-call', 'finish'];
  let comparisons = 0;
  for (const [name, text] of Object.entries(fixtures)) {
    const original = await module(text);
    const input = join(directory, `saved-branch-${name}.js`);
    writeFileSync(input, text);
    for (const api of [18, 24]) for (const level of [0, 1, 2]) {
      const label = `saved-branch-${name}-${api}-O${level}`;
      const output = join(directory, label);
      const abc = `${output}.abc`;
      const options = ['--module', '--merge-abc', `--target-api-version=${api}`, `--opt-level=${level}`];
      execFileSync(compiler, [...options, `--output=${abc}`, input]);
      execFileSync(structure, [abc, output, '--debug-artifacts', '--workers', '8']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const row = records.find(record => record.source_status !== 2);
      assert.ok(row?.source_complete, `${label} ${JSON.stringify(row?.source_failure)}`);
      const emitted = join(output, row.source);
      execFileSync(compiler, [...options, `--output=${output}-roundtrip.abc`, emitted]);
      const recovered = await module(readFileSync(emitted, 'utf8'));
      for (const shape of ['outside', 'absent', 'disabled', 'other', 'selected']) {
        for (const selected of [false, true]) for (const fault of faults) {
          assert.deepEqual(trace(recovered, shape, selected, fault), trace(original, shape, selected, fault),
            `${label}/${shape}/${selected}/${fault}`);
          ++comparisons;
        }
      }
    }
  }
  return comparisons;
}

try {
  let comparisons = 0;
  for (const [name, body] of Object.entries(cases)) {
    const source = `export function run(receiver, a) {
      let first, second, third;
      try { if (a?.b?.c) { ${body} } }
      catch (error) { return receiver.fail(error); }
    }`;
    const original = await load(source);
    if (name === 'expanded') {
      assert.deepEqual(observe(original, 'present', undefined, true), {
        result: [2, 3], events: ['b1', 'c1', 'member', 'b2', 'c2', 'b3', 'd3', 'call'],
      });
      assert.deepEqual(observe(original, 'present', 'c2', false).events,
        ['b1', 'c1', 'member', 'b2', 'c2', 'catch']);
    }
    const input = join(directory, `${name}.js`);
    writeFileSync(input, source);
    for (const level of [0, 1, 2]) {
      const output = join(directory, `${name}-${level}`);
      const abc = `${output}.abc`;
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=18',
        `--record-name=${name}`, `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(structure, [abc, output, '--debug-artifacts', '--workers', '8']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const row = records.find(record => record.planned_source?.endsWith(`/${name}.mjs`));
      assert.ok(row?.source_complete, `${name}/O${level}: ${JSON.stringify(row?.source_failure)}`);
      const recovered = await load(readFileSync(join(output, row.source), 'utf8'));
      for (const scenario of ['present', 'null', 'undefined', 'early null', 'later null', 'later undefined', 'falsy']) {
        for (const fault of [undefined, 'member', 'b1', 'c2', 'b3', 'd3', 'e4', 'call']) {
          for (const replace of [false, true]) {
            assert.deepEqual(observe(recovered, scenario, fault, replace), observe(original, scenario, fault, replace),
              `${name}/O${level} ${scenario} ${fault} ${replace}`);
            ++comparisons;
          }
        }
      }
    }
  }
  console.log(`${comparisons} nested Phi argument comparisons`);
  console.log(`${await compareSavedBranchInputs()} saved branch input comparisons`);
} finally {
  rmSync(directory, {recursive: true, force: true});
}
