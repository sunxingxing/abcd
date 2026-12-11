// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, compiler, build] = process.argv.slice(2);
const directory = mkdtempSync(join(build, 'abcd-phased-phi-argument-catch-'));
const variants = [
  ['call', 'return map.set(key, flag || check() === 2);'],
  ['coercion', 'return map.set(key, flag || -operand === 2);'],
  ['two-calls', 'return map.set(key, flag || check() === other());'],
  ['conditional', 'return map.set(key, flag ? check() === 2 : other() === 3);'],
  ['conditional-store', 'return map.set(key, map.item ? map.item : (map.item = check()));'],
  ['store-before-argument', 'return map.set(key, flag ? (map.item = check()) : other(), other());'],
  ['and', 'return map.set(key, flag && check() === 2);'],
  ['loop', 'while (advance()) { map.set(key, flag || check() === 2); }'],
  ['changed-catch-state', 'return map.set(key, flag || check() === (saved = other()));', false],
];

function observe(run, flag, number, fault) {
  const events = [];
  const failure = {};
  const saved = {};
  const nextSaved = {};
  const step = (name, value) => {
    events.push(name);
    if (events.length === fault) throw failure;
    return value;
  };
  let replaced = false;
  let itemReads = 0;
  const map = {
    get set() {
      const lookup = replaced ? 'replacement lookup' : 'original lookup';
      return step(lookup, function (key, enabled) {
        assert.equal(this, map);
        return step([lookup, key, enabled], enabled);
      });
    },
    get item() { return step('read item', flag ? ++itemReads : 0); },
    set item(value) { replaced = true; step(['write item', value]); },
  };
  const check = () => { replaced = true; return step('check', number); };
  const other = () => { replaced = true; return step('other', number === 2 ? nextSaved : 3); };
  const open = () => step('open', saved);
  const onError = (error, value) => {
    assert.equal(error, failure);
    events.push(['catch', value === saved ? 'first' : value === nextSaved ? 'second' : value]);
    return 'caught';
  };
  const operand = {[Symbol.toPrimitive]() { replaced = true; return step('convert', -number); }};
  let turns = 0;
  const advance = () => step('advance', turns++ < 2);
  return {value: run(map, 'key', flag, check, other, open, onError, operand, advance), events};
}

function observeAssignedChoice(run, shape, fault) {
  const events = [], marker = {};
  const step = (name, value) => {
    events.push(name);
    if (events.length === fault) throw marker;
    return value;
  };
  const child = {get second() { return step('second value', 'leaf'); }};
  const base = {get first() {
    return step('first value', shape === 'null-field' ? null : shape === 'missing-field' ? undefined : child);
  }};
  const value = shape === 'null' ? null : shape === 'undefined' ? undefined : base;
  const sink = {get send() {
    return step('lookup send', function (arg, tail, read) {
      assert.equal(this, sink);
      step('send');
      const saved = read();
      return [arg, tail, saved === child ? 'child' : saved];
    });
  }};
  const helper = {
    get eq() {
      Object.defineProperty(sink, 'send', {
        value() { assert.fail('argument evaluation replaced the earlier member reference'); },
      });
      return step('lookup eq', function (left, right) {
        assert.equal(this, helper);
        return step('eq', left === right);
      });
    },
    get observed() { return step('observe', 1); },
    get first() { return step('first key', 'first'); },
    get second() { return step('second key', 'second'); },
    make(key) { return step('make', key); },
    tail() { return step('tail', 'tail'); },
  };
  const result = run(sink, helper, value, error => {
    assert.equal(error, marker);
    events.push('catch');
    return 'caught';
  });
  return {result, events};
}

async function checkAssignedChoices() {
  let comparisons = 0;
  for (const discarded of [false, true]) {
    const empty = discarded ? '(helper.observed, undefined)' : 'undefined';
    const first = `helper.eq(value, null) || helper.eq(value, ${empty}) ? ${empty} : value[helper.make(helper.first)]`;
    const second = `(saved = ${first}) === null || helper.eq(saved, ${empty}) ? ${empty} : saved[helper.make(helper.second)]`;
    const source = `export function run(sink, helper, value, failure) {
      let saved;
      try { return sink.send(${second}, helper.tail(), () => saved); }
      catch (error) { return failure(error); }
    }`;
    const {run: original} = await import('data:text/javascript,' + encodeURIComponent(source));
    const name = discarded ? 'assigned-choice-observed' : 'assigned-choice';
    const input = join(directory, name + '.js');
    writeFileSync(input, source);
    for (const opt of [0, 2]) {
      const label = `${name}-O${opt}`;
      const output = join(directory, label);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=24',
        `--opt-level=${opt}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const row = records.find(record => record.source_status !== 2);
      if (discarded && opt === 0 && !row?.source_complete) {
        // This lowering keeps a separate reload before the store. It may
        // recover once that transport has its own assignment proof.
        assert.equal(row?.source_status, 3, label);
        assert.ok(row?.source_failure?.call_reference, label);
        continue;
      }
      assert.ok(row?.source_complete, `${label} ${JSON.stringify(row?.source_failure)}`);
      const {run: actual} = await import(pathToFileURL(join(output, row.source)));
      for (const shape of ['null', 'undefined', 'null-field', 'missing-field', 'child']) {
        const successful = observeAssignedChoice(original, shape, 0);
        for (let fault = 0; fault <= successful.events.length; ++fault) {
          assert.deepEqual(observeAssignedChoice(actual, shape, fault),
            observeAssignedChoice(original, shape, fault), `${label}/${shape}/${fault}`);
          ++comparisons;
        }
      }
    }
  }
  console.log(`Assigned choices in call arguments: ${comparisons} behavior comparisons passed`);
}

async function checkDeepAssignedChoices() {
  const cases = [
    {depth: 3, captured: 'bc', generator: false},
    {depth: 3, captured: 'abc', generator: true},
    {depth: 4, captured: 'abcd', generator: false},
  ];
  const keys = ['first', 'second', 'third', 'last', 'finish'];
  const empty = '(helper.observed, undefined)';
  const load = async source => (await import('data:text/javascript,' + encodeURIComponent(source))).run;
  function observe(run, fixture, stop, missing, fault) {
    const events = [];
    const marker = {};
    const step = (event, value) => {
      events.push(event);
      if (events.length === fault) throw marker;
      return value;
    };
    const failure = error => {
      assert.equal(error, marker);
      events.push('catch');
      return 'caught';
    };
    const at = level => level === stop ? missing : level < fixture.depth ? holders[level] : 'leaf';
    const holders = Array.from({length: fixture.depth}, (_, index) => ({
      get [keys[index + 1]]() { return step('read ' + keys[index + 1], at(index + 1)); },
    }));
    const source = {get first() { return step('read first', at(0)); }};
    const sink = {get send() {
      return step('lookup send', function (value, tail, read) {
        assert.equal(this, sink);
        const captured = read().map(item => holders.includes(item) ? holders.indexOf(item) : item);
        return step('send', [value, tail, captured]);
      });
    }};
    const helper = {
      ...Object.fromEntries(keys.map(key => [key, key])),
      get eq() {
        Object.defineProperty(sink, 'send', {
          value() { assert.fail('member lookup moved into the argument'); },
        });
        return step('lookup eq', function (left, right) {
          assert.equal(this, helper);
          return step('compare', left === right);
        });
      },
      get observed() { return step('fallback getter'); },
      key(name) { assert.equal(this, helper); return step('key ' + name, name); },
      tail() { assert.equal(this, helper); return step('tail', 'tail'); },
    };
    try {
      const result = run(sink, helper, source, failure);
      if (!fixture.generator) return {events, result};
      return {events, result: [result.next(), result.next()]};
    } catch (error) {
      if (error !== marker) throw error;
      return {events, result: 'thrown'};
    }
  }
  let compared = 0;
  for (const fixture of cases) {
    const variables = [...'abcd'.slice(0, fixture.depth)];
    let value = 'source[helper.key(helper.first)]';
    for (const [i, variable] of variables.entries()) {
      const save = `(${variable} = ${value})`;
      const first = i === 0 ? `helper.eq(${save}, null)` : `${save} === null`;
      const second = i < 2 ? `helper.eq(${variable}, ${empty})` : `${variable} === ${empty}`;
      value = `${first} || ${second} ? ${empty} : ${variable}[helper.key(helper.${keys[i + 1]})]`;
    }
    const call = `sink.send(${value}, helper.tail(), () => [${[...fixture.captured].join(', ')}])`;
    const body = fixture.generator ? `yield ${call};` :
      `try { return ${call}; } catch (error) { return fail(error); }`;
    const source = `export function${fixture.generator ? '*' : ''} run(sink, helper, source, fail) {
      let ${variables.join(', ')}; ${body}
    }`;
    const name = `deep-assigned-${fixture.depth}-${fixture.generator ? 'generator' : 'try'}`;
    const original = await load(source);
    const dropped = await load(source.replaceAll(empty, 'undefined'));
    assert.notDeepEqual(observe(dropped, fixture, 1, undefined, 0), observe(original, fixture, 1, undefined, 0));
    const input = join(directory, name + '.js');
    const output = join(directory, name + '-O2');
    const abc = output + '.abc';
    writeFileSync(input, source);
    execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=24',
      '--opt-level=2', `--output=${abc}`, input]);
    execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
    const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
    const record = records.find(row => row.source_status !== 2);
    assert.ok(record?.source_complete, `${name} ${JSON.stringify(record?.source_failure)}`);
    const {run: actual} = await import(pathToFileURL(join(output, record.source)));
    for (let stop = 0; stop <= fixture.depth; ++stop) for (const missing of [null, undefined]) {
      const {events} = observe(original, fixture, stop, missing, 0);
      for (let fault = 0; fault <= events.length; ++fault) {
        assert.deepEqual(observe(actual, fixture, stop, missing, fault), observe(original, fixture, stop, missing, fault),
          `${name}/${stop}/${missing}/${fault}`);
        ++compared;
      }
    }
  }
  console.log(`Deep assigned choices in call arguments: ${compared} behavior comparisons passed`);
}

function observeSavedCall(run, argument, returned, fault) {
  const events = [], marker = {};
  const step = (name, value) => {
    events.push(name);
    if (events.length === fault) throw marker;
    return value;
  };
  const firstValue = {};
  const leaf = {get second() { return step('read second', 'leaf'); }};
  const base = {
    get observed() { return step('observe empty'); },
    get out() { return step('read outer key', 'send'); },
    key(value) { return step(['compute outer key', value], value); },
    tail() { return step('tail', 'tail'); },
  };
  let targetLoaded = false, firstCalled = false;
  const helper = {
    get eq() {
      const name = targetLoaded ? 'later eq' : 'first eq';
      return step('get ' + name, function(left, right) {
        assert.equal(this, helper);
        return step(name, left === right);
      });
    },
    get method() { return step('read method name', 'method'); },
    get second() { return step('read second name', 'second'); },
    key(value) { return step(['key', value], value); },
  };
  const target = {
    get method() {
      const name = firstCalled ? 'replacement method' : 'original method';
      return step('get ' + name, function(value) {
        assert.equal(this, target);
        assert.equal(value, argument === 'fallback' ? firstValue : 'made');
        return step(name, returned === 'value' ? leaf : returned === 'null' ? null : undefined);
      });
    },
  };
  const outer = {
    get send() {
      const name = targetLoaded ? 'replacement outer method' : 'original outer method';
      return step('get ' + name, function(value, tail) {
        assert.equal(this, outer);
        return step(name, [value, tail]);
      });
    },
  };
  const globals = {
    outer: {get() { return step('load outer', outer); }},
    referenceHelper: {value: helper},
    target: {get() { targetLoaded = true; return step('load target', target); }},
    first: {value() { firstCalled = true; return step('first', firstValue); }},
    make: {value(left, right) {
      assert.equal(left, firstValue);
      assert.equal(right, firstValue);
      return step('make', argument === 'fallback' ? false : 'made');
    }},
  };
  const previous = Object.fromEntries(Object.keys(globals).map(key =>
    [key, Object.getOwnPropertyDescriptor(globalThis, key)]));
  for (const [key, descriptor] of Object.entries(globals))
    Object.defineProperty(globalThis, key, {...descriptor, configurable: true});
  try {
    return {result: run(base, helper, undefined, undefined, error => {
      assert.equal(error, marker);
      events.push('catch');
      return 'caught';
    }), events};
  } finally {
    for (const [key, descriptor] of Object.entries(previous)) {
      if (descriptor) Object.defineProperty(globalThis, key, descriptor);
      else delete globalThis[key];
    }
  }
}

async function checkNestedResultSaves() {
  let comparisons = 0;
  const contexts = [
    ['standalone', value => value],
    ['named', value => `globalThis.outer.send(${value})`],
    ['parameter', value => `globalThis.outer.send(${value})`],
    ['computed', value => `globalThis.outer[helper.key(helper.out)](${value})`],
    ['trailing', value => `globalThis.outer.send(${value}, helper.tail())`],
  ];
  for (const [context, enclose] of contexts) for (const observed of [false, true]) {
    const empty = observed ? '(helper.observed, undefined)' : 'undefined';
    const global = context === 'parameter' ? 'target' : 'globalThis.referenceHelper';
    const choice = 'globalThis.make((prior = globalThis.first()), prior) || prior';
    const inner = `globalThis.target[${global}.key(${global}.method)](${choice})`;
    const selection = `${global}.eq((held = ${inner}), null) || ${global}.eq(held, ${empty})
        ? ${empty} : held[${global}.key(${global}.second)]`;
    const source = `export function run(helper, target, value, box, failure) {
      let held, prior;
      try {
        return ${enclose(selection)};
      } catch (error) { return failure(error); }
    }`;
    const {run: original} = await import('data:text/javascript,' + encodeURIComponent(source));
    const name = `nested-result-${context}${observed ? '-observed' : ''}`;
    const input = join(directory, name + '.js');
    writeFileSync(input, source);
    for (const opt of [0, 2]) {
      const output = join(directory, `${name}-O${opt}`);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=24',
        `--opt-level=${opt}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const row = records.find(record => record.source_status !== 2);
      assert.ok(row?.source_complete, `${name}/O${opt} ${JSON.stringify(row?.source_failure)}`);
      const {run: actual} = await import(pathToFileURL(join(output, row.source)));
      for (const argument of ['primary', 'fallback']) for (const returned of ['value', 'null', 'undefined']) {
        const successful = observeSavedCall(original, argument, returned, 0);
        for (let fault = 0; fault <= successful.events.length; ++fault) {
          assert.deepEqual(observeSavedCall(actual, argument, returned, fault),
            observeSavedCall(original, argument, returned, fault), `${name}/O${opt}/${argument}/${returned}/${fault}`);
          ++comparisons;
        }
      }
    }
  }
  console.log(`Nested saved calls: ${comparisons} behavior comparisons passed`);
}

async function checkSelectedCallArms() {
  const empty = '(helper.observed, undefined)';
  const optionalRead = (value, key) => `helper.eq(${value}, null) || helper.eq(${value}, ${empty})
    ? ${empty} : ${value}[helper.key(helper.${key})]`;
  const absent = (name, value) => `helper.eq((${name} = (${value})), null) || helper.eq(${name}, ${empty})`;
  const inner = `(${absent('innerChoice', optionalRead('value', 'second'))}
    ? ${empty} : innerChoice[helper.key(helper.third)])`;
  const argument = `${absent('outerChoice', optionalRead('value', 'first'))}
    ? ${empty} : outerChoice[helper.key(helper.inner)](helper.observed, ${inner})`;
  let comparisons = 0;
  for (const [context, captured] of [['generator', false], ['generator', true], ['catch', false]]) {
    const generator = context === 'generator';
    const claim = captured ? 'helper.capture(() => outerChoice);' : '';
    const expression = `target[helper.key(helper.method)](${argument})`;
    const body = generator ? `const value = yield helper.offer(input); return ${expression};`
      : `const value = input; try { return ${expression}; } catch (error) { return helper.fail(error); }`;
    const source = `export ${generator ? 'function*' : 'function'} run(helper, target, input) {
      let outerChoice, innerChoice;
      ${claim}
      ${body}
    }`;
    const {run: original} = await import('data:text/javascript,' + encodeURIComponent(source));
    const name = `selected-arm-${context}${captured ? '-captured' : ''}`;
    const input = join(directory, name + '.js');
    const output = join(directory, name);
    const abc = output + '.abc';
    writeFileSync(input, source);
    execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=24',
      '--opt-level=2', `--output=${abc}`, input]);
    execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
    const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
    const row = records.find(record => record.source_status !== 2);
    assert.ok(row?.source_complete, `${name} ${JSON.stringify(row?.source_failure)}`);
    const {run: actual} = await import(pathToFileURL(join(output, row.source)));

    function observe(run, outer, inner, fault, resume) {
      const events = [];
      const failure = new Error('injected read');
      let readCaptured;
      const step = (name, value) => {
        events.push(name);
        if (events.length === fault) throw failure;
        return value;
      };
      const base = {get callback() {
        const original = step('get inner', function(left, right) {
          assert.equal(this, base);
          assert.equal(left, 4);
          return step('invoke inner', right);
        });
        Object.defineProperty(base, 'callback', {value() { assert.fail('re-read inner method'); }});
        return original;
      }};
      const target = {get send() {
        const original = step('get outer', function(value) {
          assert.equal(this, target);
          return step('invoke outer', value);
        });
        Object.defineProperty(target, 'send', {value() { assert.fail('re-read outer method'); }});
        return original;
      }};
      const value = outer === 'nullish-value' ? undefined : {
        get first() { return step('first', outer === 'nullish-member' ? null : base); },
        get second() { return step('second', inner ? {get third() { return step('third', 7); }} : null); },
      };
      const helper = {
        method: 'send', inner: 'callback', first: 'first', second: 'second', third: 'third',
        get observed() { return step('observed', 4); },
        eq(a, b) {
          if (readCaptured) events.push(readCaptured() === base ? 'captured base' : 'captured empty');
          return step('equal', a === b);
        },
        key(name) { return step('key ' + name, name); },
        capture(read) { readCaptured = read; step('capture'); },
        offer(input) { return step('offer', input); },
        fail(error) { assert.equal(error, failure); return step('catch', 'caught'); },
      };
      try {
        const result = run(helper, target, generator ? 11 : value);
        if (!generator) return {events, result};
        const first = result.next();
        const argument = resume === 'next' ? value : resume === 'return' ? 17 : failure;
        return {events, result: [first, result[resume](argument)]};
      } catch (error) {
        assert.equal(error, failure);
        return {events, result: 'threw'};
      }
    }
    for (const outer of ['value', 'nullish-member', 'nullish-value']) for (const inner of [false, true]) {
      for (const resume of generator ? ['next', 'return', 'throw'] : ['next']) {
        const {events} = observe(original, outer, inner, 0, resume);
        for (let fault = 0; fault <= events.length; ++fault) {
          assert.deepEqual(observe(actual, outer, inner, fault, resume),
            observe(original, outer, inner, fault, resume), `${name}/${outer}/${inner}/${fault}/${resume}`);
          ++comparisons;
        }
      }
    }
  }
  console.log(`Selected call arms: ${comparisons} behavior comparisons passed`);
}

try {
  let count = 0;
  for (const [name, body, complete = true] of variants) {
    const source = `export function run(map, key, flag, check, other, open, onError, operand, advance) {
      let saved;
      try { saved = open(); ${body} } catch (error) { return onError(error, saved); }
    }`;
    const {run: original} = await import('data:text/javascript,' + encodeURIComponent(source));
    const input = join(directory, name + '.js');
    writeFileSync(input, source);
    for (const opt of [0, 2]) {
      const output = join(directory, `${name}-O${opt}`);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=24',
        `--opt-level=${opt}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const row = records.find(record => record.source_status !== 2);
      const label = `${name}/O${opt}`;
      if (!complete && !row?.source_complete) {
        // Distinct catch inputs need their own save points. A later proof
        // can recover this case if it preserves the behavior checked below.
        assert.equal(row?.source_status, 3, label);
        assert.ok(row?.source_failure?.call_reference, label);
        continue;
      }
      assert.ok(row?.source_complete, `${label} ${JSON.stringify(row?.source_failure)}`);
      const {run: actual} = await import(pathToFileURL(join(output, row.source)));
      for (const flag of [false, true]) for (const number of [2, 3]) {
        const successful = observe(original, flag, number, 0);
        for (let fault = 0; fault <= successful.events.length; ++fault) {
          assert.deepEqual(observe(actual, flag, number, fault), observe(original, flag, number, fault),
            `${label}/${flag}/${number}/${fault}`);
          ++count;
        }
      }
    }
  }
  console.log(`Phased Phi argument catches: ${count} behavior comparisons passed`);
  await checkAssignedChoices();
  await checkDeepAssignedChoices();
  await checkNestedResultSaves();
  await checkSelectedCallArms();
} finally {
  rmSync(directory, {recursive: true, force: true});
}
