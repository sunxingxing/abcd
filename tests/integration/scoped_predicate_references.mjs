// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';
const [structure, compiler, build] = process.argv.slice(2);
const root = mkdtempSync(join(build, 'abcd-scoped-predicates-'));
const left = '(host.enabled ? (!host.primary || host.primary.setting === undefined || host.primary.setting) : flag.first)';
const right = "(flag.second && (host.parameters.options.policy === undefined || host.parameters.options.policy || host.parameters.options.policy === 'allow'))";
const compound = `${left} && host.override && ${right} ? options.first : options.second`;
const savedCalls = "host.enabled && (flag.first || options.test(host.a ?? '') || options.test(host.b ?? ''))";
const cases = [
  {label: 'discarded-import', input: '(host.enabled ? first : second, 7)', imports: true, saved: true},
  {label: 'discarded-read', input: '(host.enabled ? host.a : host.b, 7)', saved: true},
  {label: 'discarded-tail', input: '(host.enabled ? host.a : host.b, host.c)', caught: true, saved: true},
  {label: 'discarded-capture', input: '(host.enabled ? host.a : host.b, 7)', captured: true, saved: true},
  {label: 'used-read', input: 'host.enabled ? host.a : host.b'},
  {label: 'selected-call-suffix', input: "host.enabled && (flag.first || options.test(host.a ?? ''))", suffix: true},
  {label: 'selected-call-suffix-chain', input: savedCalls, suffix: true},
  {label: 'literal-call-suffix-chain', input: "host.enabled && (flag.first || ['all','self'].includes(host.a ?? '') || ['all','self'].includes(host.b ?? ''))", suffix: true},
  {label: 'nested-or', input: 'host.a ? host.b || host.c || host.d : flag.first'},
  {label: 'nested-comparison', input: 'host.a ? !host.b || host.c === undefined || host.d : flag.first'},
  {label: 'scoped-compound', input: compound, savedAt: [0]},
  {label: 'captured-compound', input: compound, captured: true, savedAt: [0]},
  {label: 'previous-direct', input: 'host.a ? host.b || host.c : flag.first'},
  {label: 'explicit-catch', input: compound, caught: true, savedAt: [0, 1, 2]},
];
const values = [undefined, null, false, 0, 2, -3, '', 'yes', NaN];
const faults = ['none', 'callee', 'a', 'b', 'c', 'd', 'enabled', 'primary', 'setting',
  'parameters', 'policy', 'flag.first', 'flag.second', 'options.first', 'options.second', 'invoke', 'replace'];
let comparisons = 0;

function source(fixture) {
  const invoke = `return receiver.run(${fixture.input});`;
  const statement = fixture.caught ? `try { ${invoke} } catch (error) { return error; }` : invoke;
  const imports = fixture.imports
    ? 'import {first, second} from "data:text/javascript,export%20const%20first=1,second=2";\n'
    : '';
  return fixture.captured ?
    `export function run(host) { return function execute(receiver, flag, options) { ${statement} }; }` :
    `${imports}export function run(receiver, host, flag, options) { ${statement} }`;
}

function observe(run, fixture, state, fault) {
  const trace = [];
  const token = {};
  const receiver = {};
  let reads = 0;
  let replaced = false;
  const event = name => {
    trace.push(name);
    if (fault === name) throw token;
    if (fault === 'replace' && name !== 'callee' && name !== 'invoke' && !replaced) {
      replaced = true;
      Object.defineProperty(receiver, 'run', {value() { throw new Error('member was read again'); }});
    }
  };
  const property = (owner, key, get, name = key) =>
    Object.defineProperty(owner, key, {configurable: true, get() { event(name); return get(); }});
  const constant = v => () => v;
  const value = (n, stride) => values[(Math.floor(state / stride) + n) % values.length];
  property(receiver, 'run', () => function (input) {
    event('invoke');
    trace.push(this === receiver);
    return input;
  }, 'callee');
  const [host, primary, parameters, nested, flag, options] = Array.from({length: 6}, () => ({}));
  property(host, 'enabled', constant(state % 2 === 0));
  property(host, 'primary', constant(state % 3 ? primary : null));
  property(primary, 'setting', () => value(reads++, 2));
  property(host, 'override', constant(value(0, 5)));
  property(host, 'parameters', constant(parameters));
  property(parameters, 'options', constant(nested));
  property(nested, 'policy', () => state % 5 === 0 ? 'allow' : value(reads++, 3));
  property(flag, 'first', constant(value(0, 8)), 'flag.first');
  property(flag, 'second', constant(state % 4 !== 0), 'flag.second');
  property(options, 'first', constant('chosen-first'), 'options.first');
  property(options, 'second', constant('chosen-second'), 'options.second');
  property(options, 'test', () => function (input) {
    event('inner-call');
    trace.push(this === options, input);
    return state % 7 === 0 || input === 'yes';
  }, 'inner-get');
  property(host, 'a', () => {
    if (fault === 'replace-inner') {
      Object.defineProperty(options, 'test', {value() { event('replacement-call'); return 'replacement'; }});
    }
    return state % 3 ? value(0, 4) : null;
  });
  property(host, 'b', constant(value(0, 2)));
  property(host, 'c', constant(value(0, 3)));
  property(host, 'd', constant(value(0, 1)));
  try {
    const result = fixture.captured ? run(host)(receiver, flag, options) : run(receiver, host, flag, options);
    return {trace, result: result === token ? 'caught' : result};
  } catch (error) {
    return {trace, failure: error === token ? 'thrown' : error.constructor.name};
  }
}

async function checkNestedLiteralPredicate() {
  const literal = `{
    payload: {items: [], color: values.color},
    title: !flags.test("a") && !flags.test("b") ? values.first :
      ((flags.test("b") ? !a : false) || !!b) ? values.second : values.third
  }`;
  const fixtures = [
    {name: 'member', expression: `target.show(${literal})`, levels: [1, 2]},
    {name: 'standalone', expression: literal, levels: [0, 1, 2]},
  ];
  function observeLiteral(run, flagsRead, a, b, fault) {
    const trace = [];
    const marker = {};
    function step(event, value) {
      trace.push(event);
      if (fault === event) throw marker;
      return value;
    }
    const target = {
      get show() {
        return step('lookup', function (input) {
          assert.equal(this, target);
          return step('call', input);
        });
      },
    };
    let bReads = 0;
    const flags = {
      test(name) {
        assert.equal(this, flags);
        if (fault === 'replace' && !bReads && name === 'a')
          Object.defineProperty(target, 'show', {value() { assert.fail('Repeated member lookup'); }});
        if (name === 'a') return step('test-a', flagsRead[0]);
        const read = ++bReads;
        return step(`test-b-${read}`, flagsRead[read]);
      },
    };
    const values = {
      get color() { return step('color', 'black'); },
      get first() { return step('first', 1); },
      get second() { return step('second', 2); },
      get third() { return step('third', 3); },
    };
    const result = run(target, a, b, flags, values);
    return {trace, result: result === marker ? 'caught' : result};
  }
  let checked = 0;
  for (const {name, expression, levels} of fixtures) {
    const code = `export function run(target, a, b, flags, values) {
      try { return ${expression}; } catch (error) { return error; }
    }`;
    const original = (await import('data:text/javascript,' + encodeURIComponent(code))).run;
    const input = join(root, `nested-literal-${name}.js`);
    writeFileSync(input, code);
    for (const api of [12, 18]) for (const level of levels) {
      const label = `nested-literal-${name}-api${api}-O${level}`;
      const output = join(root, label);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', `--target-api-version=${api}`,
        `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(structure, [abc, output, '--debug-artifacts', '--workers', '8']);
      const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const [record] = manifest.records.filter(row => row.source_status !== 2);
      assert.ok(record?.source_complete, `${label} ${JSON.stringify(record?.source_failure)}`);
      const recovered = (await import(pathToFileURL(join(output, record.source)))).run;
      for (const flagsRead of [[false, false, false], [false, true, false], [false, true, true], [true, true, false]]) {
        for (const a of [null, 1]) for (const b of [0, 'on']) {
          for (const fault of ['', 'lookup', 'color', 'test-a', 'test-b-1', 'test-b-2', 'first', 'second', 'third',
            'call', 'replace']) {
            assert.deepEqual(observeLiteral(recovered, flagsRead, a, b, fault),
              observeLiteral(original, flagsRead, a, b, fault), `${label}/${flagsRead}/${a}/${b}/${fault}`);
            checked++;
          }
        }
      }
    }
  }
  return checked;
}

async function checkAssignedArguments() {
  const source = `
    export function selected(o, t, k, x) { o.m(t[k] = {a: x ? x.a : 0}); }
    export function optional(o, t, k, x) { o.m(t[k] = {a: x?.a ?? false, b: x ? x.b : 0}); }
    export function direct(o, t, k, x) { o.m(t[k] = {a: x}); }
    export function plain(o, t, k, x) { o.m({a: x ? x.a : 0}); }
  `;
  const file = join(root, 'writes.js');
  writeFileSync(file, source);
  const original = await import('data:text/javascript,' + encodeURIComponent(source));
  function observeWrite(run, value, fail) {
    const events = [];
    let stored;
    const host = {
      get m() {
        events.push('lookup');
        return function(arg) { events.push(['invoke', this === host, arg === stored, arg]); };
      },
    };
    const target = {
      set item(arg) {
        events.push('write');
        stored = arg;
        Object.defineProperty(host, 'm', {value() { events.push('replacement'); }});
        if (fail) throw target;
      },
    };
    try { run(host, target, 'item', value); }
    catch (error) { assert.equal(error, target); events.push('caught'); }
    return events;
  }
  for (const level of [0, 1, 2]) {
    const output = join(root, 'writes' + level), abc = output + '.abc';
    execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=18',
      `--opt-level=${level}`, `--output=${abc}`, file]);
    execFileSync(structure, [abc, output, '--debug-artifacts', '--workers', '8', '--value-source']);
    const record = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'))
      .records.find(row => row.source_status !== 2);
    assert.equal(record.source_approximate, true);
    const path = join(output, record.approximate_source);
    assert.match(readFileSync(path, 'utf8'), /APPROXIMATE.*Reflect\.apply/);
    const recovered = await import(pathToFileURL(path));
    for (const name of Object.keys(original)) for (const value of [null, {a: 3, b: 5}]) {
      for (const fail of [false, true]) {
        assert.deepEqual(observeWrite(recovered[name], value, fail), observeWrite(original[name], value, fail));
      }
    }
  }
}

async function checkSavedUpdate() {
  const code = ['this', 'rows'].map((base, index) => `
    export class Writer${index} {
      run(items, rows, offset) {
        const output = [];
        try {
          for (let i = 0; i < items.length; ++i) {
            const row = rows[i];
            const result = this.sink.send(items[i], "n" + ${base}.count++ + "!", offset + i, row?.a, row?.b);
            output.push(result);
          }
        } catch (error) {
          output.forEach(item => item.close());
          throw error;
        }
        return output;
      }
    }
  `).join('\n');
  function observe(Writer, fault) {
    const trace = [];
    const sentinel = {};
    const note = entry => {
      trace.push(entry);
      if (fault === trace.length) throw sentinel;
    };
    let version = 0;
    const sink = { get send() {
      note('lookup');
      const saved = version;
      return function (...args) {
        note([saved, this === sink, ...args]);
        return { close() { note('cleanup'); } };
      };
    }};
    const writer = new Writer();
    writer.sink = sink;
    const rows = [null, {get a() { note('a'); return 2; }, get b() { note('b'); return 3; }}];
    for (const base of [writer, rows]) Object.defineProperty(base, 'count', {
      get() { note('read'); return version; },
      set(value) { note('write'); version = value; },
    });
    try { note(writer.run([1, 2], rows, 4).length); }
    catch (error) { assert.equal(error, sentinel); trace.push('caught'); }
    return trace;
  }
  const file = join(root, 'update.js');
  writeFileSync(file, code);
  const original = await import('data:text/javascript,' + encodeURIComponent(code));
  for (const level of [0, 1, 2]) {
    const output = join(root, 'update' + level), abc = output + '.abc';
    execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=18',
      `--opt-level=${level}`, `--output=${abc}`, file]);
    execFileSync(structure, [abc, output, '--debug-artifacts', '--workers', '8']);
    const record = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'))
      .records.find(row => row.source_status !== 2);
    assert.equal(record.source_approximate, true);
    assert.equal(record.source_omitted_members, undefined);
    const recovered = await import(pathToFileURL(join(output, record.approximate_source)));
    for (const name of Object.keys(original)) {
      const steps = observe(original[name], 0).length;
      for (let fault = 0; fault <= steps; ++fault)
        assert.deepEqual(observe(recovered[name], fault), observe(original[name], fault));
    }
  }
}

async function checkConditionalReceiver() {
  const variants = [
    ['nestedArgument', 'new TestClock(TestInput.round(input.item?.flag))', false],
    ['constructorChoice', 'new TestClock(input.item?.flag) || 0', false],
    ['methodChoice', 'new TestClock(input.item?.flag).read() || 0', false],
    ['constructed', 'new TestClock(input.item?.flag).read()', true],
    ['fallback', 'obj.make(input.item?.flag) || 0', true],
    ['native', 'obj.make(input.item?.flag).read()', false],
  ];
  async function observe(run, branch, fault) {
    const trace = [];
    const marker = {};
    function visit(name) {
      trace.push(name);
      if (trace.length === fault) throw marker;
    }
    const receiver = {
      get send() {
        visit('lookup');
        return function (a, b) {
          assert.equal(this, receiver);
          visit('send');
          return [a, b];
        };
      },
    };
    let first = true;
    const input = {get item() {
      visit('item');
      Object.defineProperty(receiver, 'send', {configurable: true, value() { assert.fail('second lookup'); }});
      if (first) { first = false; return branch ? {flag: true} : null; }
      return {get flag() { visit('value'); return 7; }};
    }};
    class Clock {
      constructor(value) { visit('construct'); this.value = value; }
      read() { visit('read'); return this.value; }
    }
    // The lookup itself is observable and must stay in the selected arm.
    Object.defineProperty(globalThis, 'TestClock', {
      configurable: true,
      get() { visit('constructor lookup'); return Clock; },
    });
    const helper = {
      get round() {
        visit('method lookup');
        return function (value) {
          assert.equal(this, helper);
          visit('round');
          return value;
        };
      },
    };
    Object.defineProperty(globalThis, 'TestInput', {
      configurable: true,
      get() { visit('helper lookup'); return helper; },
    });
    const obj = {
      read() { visit('first'); return 9; },
      get() { visit('receiver'); return receiver; },
      make(value) { visit('make'); return new TestClock(value); },
    };
    try { return [trace, JSON.stringify(await run(obj, input))]; }
    catch (error) { assert.equal(error, marker); return [trace, 'throw']; }
    finally { delete globalThis.TestClock; delete globalThis.TestInput; }
  }
  for (const [label, expression, saved] of variants) {
    const source = `export async function run(obj, input) {
      const a = obj.read(input);
      return await obj.get().send(a, input.item?.flag ? undefined : ${expression});
    }`;
    const file = join(root, label + '.js');
    writeFileSync(file, source);
    const original = await import('data:text/javascript,' + encodeURIComponent(source));
    for (const level of [0, 1, 2]) {
      const output = join(root, label + level), abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=18',
        '--opt-level=' + level, '--output=' + abc, file]);
      execFileSync(structure, [abc, output, '--debug-artifacts', '--workers', '8']);
      const record = JSON.parse(readFileSync(join(output, 'manifest.json'))).records.find(r => r.source_status !== 2);
      assert.equal(record.source_status, saved ? 5 : 0, output);
      const path = join(output, record.source ?? record.approximate_source);
      if (saved) assert.match(readFileSync(path, 'utf8'), /APPROXIMATE.*Reflect\.apply/);
      const recovered = await import(pathToFileURL(path));
      for (const branch of [false, true]) {
        const [trace] = await observe(original.run, branch, 0);
        for (let fault = 0; fault <= trace.length; ++fault)
          assert.deepEqual(await observe(recovered.run, branch, fault), await observe(original.run, branch, fault));
      }
    }
  }
}

// Crossing exits can leave the two nullish guards in separate labelled
// blocks. A saved call must use the original receiver and getter result.
async function checkGuardedExits() {
  function trace(run, flags, fault) {
    const events = [];
    const thrown = {};
    function observe(name) {
      events.push(name);
      if (fault === name) throw thrown;
    }
    const receiver = new Proxy({}, {
      get(target, key) {
        observe(key);
        if (fault === 'absent') return undefined;
        if (fault === 'noncallable') return 0;
        return function (...args) {
          observe('call');
          events.push(this === receiver, ...args);
        };
      },
    });
    const obj = {
      skip: flags & 1, done: flags & 2, pick: flags & 4,
      get left() { observe('left'); return fault === 'null' ? null : receiver; },
      get right() { observe('right'); return receiver; },
      get arg() { observe('arg'); return 7; },
      get more() { observe('more'); return 9; },
    };
    try { run(obj); }
    catch (error) { events.push(error === thrown ? 'fault' : error.name); }
    return events;
  }
  for (const [label, branch, args] of [
    ['direct', false, 'o.arg'], ['branch', true, 'o.arg'], ['pair', true, 'o.arg, o.more'],
  ]) {
    const call = `o.left?.take?.(${args});`;
    const code = `export function run(o) {
      outside: {
        inside: {
          if (o.skip) break inside;
          if (o.done) break outside;
          ${branch ? 'if (o.pick) {' + call + '} else {o.right?.visit?.();}' : call}
        }
        o.left?.end?.();
      }
    }`;
    const file = join(root, 'exits-' + label + '.js');
    writeFileSync(file, code);
    const original = (await import('data:text/javascript,' + encodeURIComponent(code))).run;
    for (const level of [0, 1, 2]) {
      const output = join(root, 'exits-' + label + level), abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=18',
        '--opt-level=' + level, '--output=' + abc, file]);
      execFileSync(structure, [abc, output, '--debug-artifacts', '--workers', '8']);
      const row = JSON.parse(readFileSync(join(output, 'manifest.json'))).records.find(r => r.source_status !== 2);
      const saved = branch && level === 0;
      assert.equal(row.source_status, saved ? 5 : 0, label);
      const path = join(output, row.source ?? row.approximate_source);
      assert.equal(/Reflect\.apply/.test(readFileSync(path, 'utf8')), saved);
      const recovered = (await import(pathToFileURL(path))).run;
      for (let flags = 0; flags < 8; flags++) {
        for (const fault of [null, 'null', 'absent', 'noncallable', 'left', 'right',
          'take', 'visit', 'end', 'arg', 'more', 'call']) {
          assert.deepEqual(trace(recovered, flags, fault), trace(original, flags, fault),
            `${label}/O${level}/${flags}/${fault}`);
          comparisons++;
        }
      }
    }
  }
}

try {
  await checkGuardedExits();
  await checkConditionalReceiver();
  await checkSavedUpdate();
  await checkAssignedArguments();
  const nestedLiteralComparisons = await checkNestedLiteralPredicate();
  console.log(JSON.stringify({nestedLiteralComparisons}));
  for (const fixture of cases) {
    const code = source(fixture);
    const file = join(root, fixture.label + '.js');
    writeFileSync(file, code);
    const original = (await import('data:text/javascript,' + encodeURIComponent(code))).run;
    for (const level of [0, 1, 2]) {
      const label = `${fixture.label}-O${level}`;
      const abc = join(root, label + '.abc');
      const output = join(root, label);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', `--target-api-version=${fixture.suffix ? 18 : 12}`,
        `--opt-level=${level}`, `--output=${abc}`, file]);
      execFileSync(structure, [abc, output, '--debug-artifacts', '--workers', '8', '--value-source']);
      const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const records = manifest.records.filter(row => row.source_status !== 2);
      assert.equal(records.length, 1, label);
      const [record] = records;
      const saved = fixture.saved || fixture.savedAt?.includes(level);
      if (saved) {
        assert.equal(record.source_approximate, true, label);
        assert.equal(record.source_complete, false, label);
        assert.equal(record.incomplete_source, undefined, label);
      } else assert.equal(record.source_complete, true, label);
      const path = join(output, record.source ?? record.approximate_source);
      if (saved) assert.match(readFileSync(path, 'utf8'), /APPROXIMATE.*Reflect\.apply/);
      execFileSync(process.execPath, ['--check', path]);
      const recovered = (await import(pathToFileURL(path))).run;
      for (let state = 0; state < 48; state++) {
        for (const fault of fixture.suffix ? [...faults, 'inner-get', 'inner-call', 'replace-inner'] : faults) {
          assert.deepEqual(observe(recovered, fixture, state, fault), observe(original, fixture, state, fault),
            `${label}/${state}/${fault}`);
          comparisons++;
        }
      }
    }
  }
} finally {
  rmSync(root, {recursive: true, force: true});
}
console.log(JSON.stringify({comparisons}));
