// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {dirname, join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, compiler] = process.argv.slice(2);
const base = 'left() * right() + state.model?.size';
const composed = base + ' * (defaults.amount ?? 0)';
const optionalSum = '(state.model?.label ?? "") + state.model?.size';
const variants = {
  twoInArm: `receiver.resize(flag.selected ? ${base} : ${composed})`,
  threeInArm: `receiver.resize(flag.selected ? ${base} : ${composed} / (defaults.scale ?? 1))`,
  twoInArmAndSuffix: `receiver.resize((flag.selected ? ${base} : ${composed}) * (defaults.scale ?? 1))`,
  oneInEachArmAndSuffix: `receiver.resize((flag.selected ? ${base} : ${base}) * (defaults.scale ?? 1))`,
  returnWithoutMember: `flag.selected ? ${base} : ${composed}`,
  memberWithoutOuterSelection: `receiver.resize(${composed})`,
  testedAndKeptWithSibling: `receiver.resize({ value: flag.selected ? ${optionalSum} : state.model?.size })`,
  testedAndKeptInBothArms: `receiver.resize({ value: flag.selected ? ${optionalSum} : (${optionalSum}) * defaults.scale })`,
};
const selectedArguments = {
  siblings: 'receiver.resize(new Size(left?.size, right?.size))',
  four: 'receiver.resize(new Size(left?.size, right?.size, data?.size, last?.size))',
  ordered: 'receiver.resize(new Size(data.before, flag.selected ? left : undefined, right?.size, data.after))',
  computed: 'receiver[data.key](new Size(left?.map(() => data.value), right?.size).value)',
  arithmetic: 'receiver.resize(new Size(left?.size, right?.size).value + data.after)',
  awaited: 'await receiver.resize(new Size(left?.size, right?.size))',
  finalized: 'receiver.resize(new Size(left?.size, right?.size))',
};
const sharedPrefixes = {
  sharedArms: 'receiver.send((value = fn(), input ? first : value), input ? other : (other ? data.last : value), other ? selected : value)',
  sharedReads: 'receiver.send((value = fn(), input ? first : value), input ? value.key : (other ? data.last : value), other ? selected : value)',
  nestedCalls: 'fn(receiver.send((value = fn(), input ? first : value), other ? data.last : value, other ? receiver.read(value) : first))',
  // The optimized compiler shares the first default load across later arms.
  sharedDefaults: 'receiver.send(data.first, input?.value ?? 0, data.second?.flag ?? false, other?.items?.length ?? 0)',
  repeatedDefaults: 'receiver.send(input?.value ?? 0, other?.value ?? 0, data.third?.value ?? 0)',
};

async function checkAccessorFallback(root) {
  const fields = '{ get action() { return host.callback; }, edge: -offset, watched: [host.focus] }';
  const variants = [
    ['accessor-fallback', `return receiver.configure(host.options || ${fields});`],
    ['accessor-fallback-optional', `return receiver.configure(host.current?.options || ${fields});`],
  ];
  function observe(run, options, fault) {
    const trace = [];
    const failure = new Error('probe');
    const at = name => {
      trace.push(name);
      if (name === fault) throw failure;
    };
    const existing = {action: 10};
    const receiver = {get configure() {
      at('lookup');
      return function (value) {
        at('call');
        const descriptor = Object.getOwnPropertyDescriptor(value, 'action');
        trace.push({receiver: this === receiver, existing: value === existing, keys: Object.keys(value),
          getter: typeof descriptor.get, enumerable: descriptor.enumerable, configurable: descriptor.configurable,
          edge: value.edge, watch: value.watched?.[0]});
        return value.action;
      };
    }};
    const host = {
      get current() { at('current'); return options === 'absent' ? undefined : host; },
      get options() {
        at('options');
        Object.defineProperty(receiver, 'configure', {value() { assert.fail('the member was looked up again'); }});
        return options === 'present' ? existing : 0;
      },
      get focus() { at('focus'); return 7; },
      get callback() { at('getter'); return 5; },
      fail(error) { assert.equal(error, failure); trace.push('catch'); return 'caught'; },
    };
    try {
      return {value: run(receiver, host), trace};
    } catch (error) {
      assert.equal(error, failure);
      return {value: 'threw', trace};
    }
  }
  let checked = 0;
  for (const [name, body] of variants) {
    const source = `export function run(receiver, host) { const offset = 1; ${body} }`;
    const expected = (await import('data:text/javascript,' + encodeURIComponent(source))).run;
    const input = join(root, name + '.js');
    writeFileSync(input, source);
    for (const opt of [0, 1, 2]) {
      const output = join(root, `${name}-O${opt}`);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=12',
        `--opt-level=${opt}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      assert.ok(record?.source_complete, `${name}/O${opt} ${JSON.stringify(record?.source_failure)}`);
      const actual = (await import(pathToFileURL(join(output, record.source)))).run;
      for (const options of ['present', 'falsy', 'absent']) {
        const normal = observe(expected, options);
        for (const fault of [undefined, ...normal.trace.filter(event => typeof event === 'string')]) {
          assert.deepEqual(observe(actual, options, fault), observe(expected, options, fault),
            `${name}/O${opt}/${options}/${fault}`);
          ++checked;
        }
      }
    }
  }
  return checked;
}

async function checkRetainedCallCompletions(root) {
  const inputModule = './retained-call-inputs.mjs';
  const inputs = 'export let source, data; export function setInputs(s, d) { source = s; data = d; }';
  const optionalRead = (saved, key, {directNull = false, directUndefined = false} = {}) => {
    const empty = '(config.hole, undefined)';
    const assignment = `(${saved} = source[config.key(config.${key})])`;
    const nullTest = directNull ? `${assignment} === null` : `config.equal(${assignment}, null)`;
    const undefinedTest = directUndefined ? `${saved} === ${empty}` : `config.equal(${saved}, ${empty})`;
    return `(${nullTest} || ${undefinedTest} ? ${empty} : ${saved}[config.key(config.other)])`;
  };
  const first = optionalRead('a', 'name');
  const second = optionalRead('b', 'next');
  const third = optionalRead('c', 'last');
  const prefix = `
    const earlier = config.outer(config.join(config.join(config.join(
      data[config.key(config.zero)], ${first}), ${second}), ${third}), false);
    let ready = config.ready(${first}, ${second});
    if (ready) ready = config.check(${third});`;
  const branch = 'if (ready && !earlier && !config.flag) return config.no(); return config.yes();';
  const inner = `config.join(data[config.key(config.zero)], ${first})`;
  const arithmeticCall = (operand, last = third) => `config.outer(config.join(${operand}, ${last}), false)`;
  const addition = arithmeticCall(`${inner} + ${second}`);
  const protectedReturn = expression => `try { return ${expression}; }
    catch (error) { return config.fail(error); }`;
  const nativeSecond = optionalRead('b', 'next', {directNull: true, directUndefined: true});
  const nativeThird = optionalRead('c', 'last', {directNull: true});
  const nativeAddition = arithmeticCall(`${inner} + ${nativeSecond}`, nativeThird);
  const earlySelection = optionalRead('b', 'next', {directNull: true});
  const selectedArithmetic = operator =>
    `config.outer((${inner} ${operator} ${earlySelection}) + ${third}, false)`;
  const cases = {
    retainedCallBranch: `try { ${prefix} ${branch} } catch (error) { return config.fail(error); }`,
    retainedCallArgument: `try { ${prefix}
      return config.input(ready && !earlier ? config.no() : config.yes(), ${second});
    } catch (error) { return config.fail(error); }`,
    retainedCallPlain: prefix + branch,
    nestedCallAddition: protectedReturn(addition),
    nestedCallComparison: protectedReturn(arithmeticCall(`${inner} > ${second}`)),
    nestedCallProduct: protectedReturn(arithmeticCall(`(${inner} + ${second}) * config.scale`)),
    nestedCallBeforeTry: `const result = ${addition}; ${protectedReturn('config.post(result)')}`,
    nativeTestAddition: protectedReturn(nativeAddition),
    nativeTestSubtraction: protectedReturn(arithmeticCall(`${inner} - ${nativeSecond}`, nativeThird)),
    nativeTestBeforeTry: `const result = ${nativeAddition}; ${protectedReturn('config.post(result)')}`,
    selectedArithmeticArgument: protectedReturn(selectedArithmetic('+')),
    selectedSubtractionArgument: protectedReturn(selectedArithmetic('-')),
    selectedArgumentBeforeTry: `const result = ${selectedArithmetic('+')};
      ${protectedReturn('config.post(result)')}`,
  };
  function observe(make, setInputs, mode, fault) {
    const trace = [];
    const failure = new Error('call completion probe');
    const at = (event, ...args) => {
      trace.push([event, ...args]);
      if (trace.length === fault) throw failure;
    };
    const config = {
      zero: 'zero', name: 'name', next: 'next', last: 'last', other: 'other',
      get hole() { at('hole'); },
      get flag() { at('flag'); return mode === 'flag'; },
      get scale() { at('scale'); return 2; },
      fail(error) { assert.equal(error, failure); at('catch'); return 'caught'; },
    };
    const selected = {get other() { at('selected value'); return 11; }};
    const coercible = { [Symbol.toPrimitive](hint) { at('coerce inner', hint); return 9; } };
    const observeValue = value => {
      if (value === selected) return 'selected input';
      if (value === coercible) return 'inner result';
      return Array.isArray(value) ? value.map(observeValue) : value;
    };
    const calls = {
      join: (a, b) => a === 7 ? coercible : [a, b],
      outer: () => mode === 'earlier',
      ready: () => mode !== 'not-ready',
      check: () => mode !== 'check-false',
      equal: (a, b) => a === b,
      key: value => value,
      input: (choice, val) => [choice, val],
      post: value => value,
      yes: () => 'yes',
      no: () => 'no',
    };
    for (const [name, implementation] of Object.entries(calls)) {
      Object.defineProperty(config, name, {get() {
        at(`read ${name}`);
        return function(...args) {
          assert.equal(this, config);
          at(`call ${name}`, ...args.map(observeValue));
          return implementation(...args);
        };
      }});
    }
    setInputs({
      get name() { at('source name'); return null; },
      get next() { at('source next'); return mode === 'not-ready' ? null : selected; },
      get last() { at('source last'); return undefined; },
    }, {get zero() { at('initial value'); return 7; }});
    let exposed;
    const run = make(config, value => { exposed = value; });
    assert.equal(exposed, run);
    try {
      return {trace, result: run()};
    } catch (error) {
      assert.equal(error, failure);
      return {trace, result: 'threw'};
    }
  }
  const inputPath = join(root, inputModule);
  writeFileSync(inputPath, inputs);
  const {setInputs} = await import(pathToFileURL(inputPath));
  let checked = 0;
  for (const [name, body] of Object.entries(cases)) {
    const fixture = `import {source, data} from "${inputModule}";
      export function make(config, expose) {
        function run() { let a, b, c; ${body} }
        expose(run);
        return run;
      }`;
    const input = join(root, name + '.js');
    const original = join(root, name + '.mjs');
    writeFileSync(input, fixture);
    writeFileSync(original, fixture);
    const expected = (await import(pathToFileURL(original))).make;
    for (const opt of [0, 1, 2]) {
      const label = `${name}-O${opt}`;
      const output = join(root, label);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=24',
        `--opt-level=${opt}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      assert.ok(record?.source_complete, `${label} ${JSON.stringify(record?.source_failure)}`);
      const published = join(output, record.source);
      const restoredInput = join(dirname(published), inputModule);
      writeFileSync(restoredInput, inputs);
      const actual = (await import(pathToFileURL(published))).make;
      const restored = await import(pathToFileURL(restoredInput));
      for (const mode of ['not-ready', 'check-false', 'earlier', 'flag', 'selected']) {
        const normal = observe(expected, setInputs, mode, 0);
        for (let fault = 0; fault <= normal.trace.length; ++fault) {
          assert.deepEqual(observe(actual, restored.setInputs, mode, fault),
            observe(expected, setInputs, mode, fault), `${label}/${mode}/${fault}`);
          ++checked;
        }
      }
    }
  }
  return checked;
}

async function checkMemberArgumentPredicatePrefixes(root) {
  const empty = '(target.none, undefined)';
  const read = 'values[target.name(target.chosen)]';
  const choice = (saved, first) =>
    `target.eq(${first}, null) || target.eq(${saved}, ${empty}) ? ${empty} : ${saved}[key]`;
  const fixtures = [
    {name: 'saved-predicate-named', member: 'target.send', tail: ''},
    {name: 'saved-predicate-computed', member: 'table[target.name(target.field)]',
      tail: `let later; return ${choice('later', `later = ${read}`)};`},
    {name: 'earlier-predicate-named', member: 'target.send', earlier: true, strict: true},
    {name: 'earlier-predicate-computed', member: 'table[target.name(target.field)]', earlier: true},
    {name: 'nested-predicate-prefix-named', member: 'target.send', nested: true},
    {name: 'nested-predicate-prefix-computed', member: 'table[target.name(target.field)]', nested: true, inverted: true},
    {name: 'nested-strict-prefix-named', member: 'target.send', nested: true, strict: true},
    {name: 'nested-strict-prefix-computed', member: 'table[target.name(target.field)]',
      nested: true, strict: true, inverted: true, extraRead: true},
    {name: 'nested-strict-interleaved', member: 'target.send', nested: true, strict: true, interleaved: true},
  ];
  const sourceFor = ({member, tail}, early) => `export function build(target) {
    return (table, values, key) => {
      try {
        let saved${early ? ' = ' + read : ''};
        ${member}(target.head(target.path) + (${choice('saved', early ? 'saved' : `saved = ${read}`)}));
        ${tail}
      } catch (error) { return target.fail(error); }
    };
  }`;
  const earlierSource = ({member, strict}, discarded) => {
    const fallback = discarded ? empty : 'undefined';
    const test = `target.eq(value, ${fallback})`;
    const select = (key, second = test) =>
      `(target.eq(value, null) || ${second} ? ${fallback} : value[target.name(target.${key})])`;
    const first = select('first', strict ? `value === ${fallback}` : test);
    return `export function build(target, table) {
      function run(value) {
        try { return ${member}(${first} + ${select('second')}, ${select('third')}); }
        catch (error) { return target.fail(error); }
      }
      return run;
    }`;
  };
  const nestedSource = ({member, inverted, strict, extraRead, interleaved}, discarded) => {
    const first = 'target.eq(value, null)';
    const operand = discarded ? (extraRead ? '(target.none, target.also, undefined)' : empty) : 'undefined';
    const left = interleaved ? (discarded ? 'target.observe(value)' : '(target.none, target.observe(value))') : 'value';
    const second = strict ? `(${left} !== ${operand})` : `target.eq(value, ${operand})`;
    const selected = inverted ? `!${first} ? fallback : (!${second} ? fallback : value)` :
      `${first} ? (${second} ? value : fallback) : fallback`;
    return `export function build(target, table) {
      return function run(value, fallback) { return ${member}(${selected}); };
    }`;
  };
  const load = async source => (await import('data:text/javascript,' + encodeURIComponent(source))).build;
  function observe(build, fixture, state, fault) {
    const trace = [];
    const failure = new Error('injected');
    const at = (event, result) => {
      trace.push(event);
      if (trace.length === fault) throw failure;
      return result;
    };
    const chosen = {
      get item() { return at('chosen value', 7); },
      get first() { return at('first value', {[Symbol.toPrimitive]() { return at('coerce first', 7); }}); },
      get second() { return at('second value', 9); },
      get third() { return at('third value', 11); },
    };
    const value = state === 'null' ? null : state === 'undefined' ? undefined : chosen;
    const values = {get current() { return at('read value', value); }};
    const key = {[Symbol.toPrimitive]() { return at('coerce selected key', 'item'); }};
    let argumentsSeen;
    function send(receiver) {
      return at('read member', function (...args) {
        assert.equal(this, receiver);
        at('invoke member');
        argumentsSeen = args.map(arg => arg === chosen ? 'chosen' : arg);
      });
    }
    const table = {get send() { return send(table); }};
    const replaceMember = () => {
      for (const receiver of [table, target])
        Object.defineProperty(receiver, 'send', {value() { assert.fail('late member lookup'); }});
    };
    const target = {
      chosen: 'current', field: 'send', path: 'path', first: 'first', second: 'second', third: 'third',
      get send() { return send(target); },
      get none() { return at('read ignored member'); },
      get also() { return at('read second ignored member'); },
      get eq() {
        if (fixture.earlier || fixture.nested) replaceMember();
        return at('read comparison', function (left, right) {
          assert.equal(this, target);
          assert.equal(left, value);
          const matches = fixture.nested ? state === 'value' || (state === 'undefined' && right === null) : left === right;
          return at(right === null ? 'compare null' : 'compare undefined', matches);
        });
      },
      name(name) { assert.equal(this, target); return at(`compute ${name}`, name); },
      observe(value) { assert.equal(this, target); return at('read earlier comparison operand', value); },
      head(name) {
        assert.equal(this, target);
        assert.equal(name, 'path');
        replaceMember();
        return at('head', {[Symbol.toPrimitive]() { return at('coerce head', 5); }});
      },
      fail(error) { assert.equal(error, failure); trace.push('catch'); return 'caught'; },
    };
    const run = build(target, table);
    try {
      let result;
      if (fixture.nested) result = run(value, 15);
      else if (fixture.earlier) result = run(value);
      else result = run(table, values, key);
      return {trace, result, argumentsSeen};
    } catch (error) {
      assert.equal(error, failure);
      return {trace, result: 'threw', argumentsSeen};
    }
  }
  let checked = 0, earlierComparisons = 0, nestedComparisons = 0, strictComparisons = 0;
  for (const fixture of fixtures) {
    const source = fixture.nested ? nestedSource(fixture, true) :
      fixture.earlier ? earlierSource(fixture, true) : sourceFor(fixture, false);
    const original = await load(source);
    const changed = await load(fixture.nested ? nestedSource(fixture, false) :
      fixture.earlier ? earlierSource(fixture, false) : sourceFor(fixture, true));
    assert.notDeepEqual(observe(changed, fixture, 'value', 0), observe(original, fixture, 'value', 0));
    const input = join(root, fixture.name + '.js');
    writeFileSync(input, source);
    for (const opt of [0, 1, 2]) {
      const label = `${fixture.name}-O${opt}`;
      const output = join(root, label);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=24',
        `--opt-level=${opt}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      // A saved receiver keeps the interleaved getter after the throwing left operand.
      if (fixture.interleaved && !record.source_complete) assert.equal(record.source_approximate, true, label);
      else assert.ok(record?.source_complete, `${label} ${JSON.stringify(record?.source_failure)}`);
      const actual = (await import(pathToFileURL(join(output, record.source ?? record.approximate_source)))).build;
      for (const state of ['null', 'undefined', 'value']) {
        const {trace} = observe(original, fixture, state, 0);
        for (let fault = 0; fault <= trace.length; ++fault) {
          assert.deepEqual(observe(actual, fixture, state, fault), observe(original, fixture, state, fault),
            `${label}/${state}/${fault}`);
          if (fixture.strict && fixture.nested) ++strictComparisons;
          else if (fixture.nested) ++nestedComparisons;
          else if (fixture.earlier) ++earlierComparisons;
          else ++checked;
        }
      }
    }
  }
  return {savedPredicateComparisons: checked, earlierComparisons, nestedComparisons, strictComparisons};
}

async function checkNestedPredicateKeeps(root) {
  const empty = '(helper.observed, undefined)';
  const first = `helper.eq(value, null) || helper.eq(value, ${empty})
    ? ${empty} : value[helper.key(helper.first)]`;
  const second = `helper.eq((prior = (${first})), null) || helper.eq(prior, ${empty})
    ? ${empty} : prior[helper.key(helper.second)]`;
  const guardedRead = (input, key) => `helper.eq((prior = (${input})), null) ||
    helper.eq(prior, ${empty}) ? ${empty} : prior[helper.key(helper.${key})]`;
  const nestedRead = guardedRead(guardedRead('helper.data[helper.key(helper.first)]', 'link'), 'third');
  const inheritedPredicate = guardedRead('helper.data[helper.key(helper.fourth)]', 'third');
  const inheritedValue = guardedRead('helper.data[helper.key(helper.first)]', 'fifth');
  const inheritedArm = `(${inheritedPredicate}) ? (${inheritedValue}) : helper.p()`;
  const comparisonValue = guardedRead('helper.data[helper.key(helper.first)]', 'third');
  const compares = `(${comparisonValue}) > helper.observed`;
  const sharedImport = './shared-predicate-input.mjs';
  const imported = `import { val as imported } from "${sharedImport}";\n`;
  const moduleSource = 'export const val = { fourth: "imported" };';
  const fallbackValue = 'helper.p()';
  const arrayChoice = `helper.flag ? [(${second})] : [helper.q()]`;
  const choose = expression => `helper.check(${expression}) ? helper.yes() : helper.no()`;
  const keyChoice = test => `(${test} ? ${empty} : value[helper.key(helper.inner)])`;
  const callKey = keyChoice(`helper.eq(value, null) || helper.eq(value, ${empty})`);
  const strictKey = keyChoice(`value === null || value === ${empty}`);
  const keyedArm = key => `((prior = (${first})) === null || prior === ${empty} ? ${empty} : prior[${key}])`;
  const testedArm = key => `(saved = ${keyedArm(key)}) === null || helper.eq(saved, ${empty})
    ? ${empty} : saved[helper.key(helper.fifth)]`;
  const variants = {
    keptArgument: `(${first}) || helper.p() || helper.q()`,
    keptPredicate: choose(`(${first}) || helper.p() || helper.q()`),
    nestedKeptPredicate: choose(`(${second}) || helper.p() || helper.q()`),
    sharedJoin: `helper.flag ? (${nestedRead}) : (${inheritedArm})`,
    sharedJoinSingle: `helper.flag ? helper.q() : (${inheritedArm})`,
    localJoin: inheritedArm,
    sharedFalseArm: `helper.flag && (${compares}) ? helper.yes() : ${fallbackValue}`,
    sharedTrueArm: `!helper.flag || (${compares}) ? ${fallbackValue} : helper.yes()`,
    sharedReversedComparison: `helper.flag && (helper.observed > (${comparisonValue})) ? helper.yes() : ${fallbackValue}`,
    guardedImportArm: `helper.flag && (${compares}) ? helper.yes() : imported[helper.key(helper.fourth)]`,
    localComparison: `(${compares}) ? helper.yes() : ${fallbackValue}`,
    arrayArm: arrayChoice,
    arrayBothArms: `helper.flag ? [(${second}), helper.p()] : [helper.q(), (${second})]`,
    arrayField: `{ data: ${arrayChoice} }`,
    arrayFieldWithSiblings: `{ fixed: 12, before: helper.p(), data: ${arrayChoice}, after: helper.q() }`,
    testedArmWithCallKey: testedArm(callKey),
    testedArmWithStrictKey: testedArm(strictKey),
    testedArmWithDirectKey: testedArm('helper.key(helper.link)'),
    untestedArmWithCallKey: keyedArm(callKey),
  };
  function observe(run, input, fallback, failureIndex = -1) {
    const trace = [];
    const failure = new Error('probe');
    const at = name => {
      trace.push(name);
      if (trace.length === failureIndex) throw failure;
    };
    const selected = {
      get second() { at('second'); return input === 'truthy' ? 7 : 0; },
      get link() { at('link'); return input === 'truthy' ? selected : 0; },
      get third() { at('third'); return input === 'truthy' ? 7 : 0; },
      get fifth() { at('fifth'); return input === 'truthy' ? 'last' : 0; },
    };
    const child = input === 'null' ? null : input === 'undefined' ? undefined : selected;
    const value = input === 'null' ? null : input === 'undefined' ? undefined : {
      get first() { at('first'); return input === 'truthy' ? selected : 0; },
      get inner() { at('inner key'); return 'link'; },
    };
    const encode = item => item === selected ? 'selected' : item;
    const target = { get send() {
      at('read member');
      return function(item) {
        assert.equal(this, target);
        at('invoke');
        return encode(item);
      };
    }};
    const helper = {
      method: 'send', first: 'first', second: 'second', link: 'link',
      third: 'third', fourth: 'fourth', fifth: 'fifth', inner: 'inner',
      get flag() { at('flag'); return fallback === 'p'; },
      get data() {
        at('data');
        return {
          get first() { at('data first'); return child; },
          get fourth() { at('data fourth'); return child; },
        };
      },
      get observed() {
        at('discarded getter');
        Object.defineProperty(target, 'send', {configurable: true, value() { assert.fail('re-read member'); }});
        return 3;
      },
      eq(a, b) { at('eq'); return a === b; },
      key(key) { at(`key ${key}`); return key; },
      p() { at('p'); return fallback === 'p' ? 'p' : 0; },
      q() { at('q'); return fallback === 'q' ? 'q' : 0; },
      check(result) { at('check'); return !!result; },
      yes() { at('yes'); return 'yes'; },
      no() { at('no'); return 'no'; },
    };
    try {
      return {trace, value: run(helper, target, value)};
    } catch (error) {
      assert.equal(error, failure);
      return {trace, value: 'threw'};
    }
  }
  let checked = 0;
  writeFileSync(join(root, sharedImport), moduleSource);
  for (const [name, expression] of Object.entries(variants)) {
    const usesImport = name === 'guardedImportArm';
    const fixture = (usesImport ? imported : '') + `export function run(helper, target, value) {
      let prior, saved;
      return target[helper.key(helper.method)](${expression});
    }`;
    const loadFixture = async (source, suffix) => {
      const path = join(root, name + suffix + '.mjs');
      writeFileSync(path, source);
      return (await import(pathToFileURL(path))).run;
    };
    const expected = await loadFixture(fixture, '');
    const dropped = await loadFixture(fixture.replaceAll(empty, 'undefined'), '-dropped');
    const needsFlag = name.startsWith('array') ||
      ['sharedFalseArm', 'sharedTrueArm', 'sharedReversedComparison', 'guardedImportArm'].includes(name);
    const exercised = needsFlag ? 'p' : 'q';
    assert.notDeepEqual(observe(dropped, 'null', exercised), observe(expected, 'null', exercised));
    if (name === 'testedArmWithCallKey' || name === 'testedArmWithStrictKey') {
      const withoutKeyChoice = await loadFixture(fixture.replaceAll(callKey, 'helper.key(helper.link)')
        .replaceAll(strictKey, 'helper.key(helper.link)'), '-direct-key');
      assert.deepEqual(observe(withoutKeyChoice, 'null', exercised), observe(expected, 'null', exercised));
      assert.notDeepEqual(observe(withoutKeyChoice, 'truthy', exercised), observe(expected, 'truthy', exercised));
    }
    const input = join(root, name + '.js');
    writeFileSync(input, fixture);
    for (const opt of [0, 1, 2]) {
      const output = join(root, `${name}-O${opt}`);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=24',
        `--opt-level=${opt}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      assert.ok(record?.source_complete, `${name}/O${opt} ${JSON.stringify(record?.source_failure)}`);
      const published = join(output, record.source);
      if (usesImport) writeFileSync(join(dirname(published), sharedImport), moduleSource);
      const actual = (await import(pathToFileURL(published))).run;
      for (const state of ['null', 'undefined', 'truthy', 'falsy']) for (const fallback of ['p', 'q', 'none']) {
        const {trace} = observe(expected, state, fallback);
        for (let fault = 0; fault <= trace.length; ++fault) {
          assert.deepEqual(observe(actual, state, fallback, fault), observe(expected, state, fallback, fault),
            `${name}/O${opt}/${state}/${fallback}/${fault}`);
          ++checked;
        }
      }
    }
  }
  return checked;
}

async function checkConstructionConditionSnapshots(root) {
  const observations = {
    saved: 'current === (helper.observed, undefined)',
    reversed: '(helper.observed, undefined) === current',
    loose: 'current == (helper.observed, null)',
  };
  function observe(make, initial, flag, fault = 0) {
    const trace = [];
    const failure = new Error('injected error');
    const at = name => {
      trace.push(name);
      if (trace.length === fault) throw failure;
    };
    const item = label => ({get detail() { at(label); return label; }});
    const target = {get send() {
      at('member');
      return function(...values) {
        assert.equal(this, target);
        at('invoke');
        return values;
      };
    }};
    let set;
    const helper = {
      get flag() { at('flag'); return flag; },
      get observed() { at('observed'); set(item('replacement')); },
      first() { at('first'); return 'first'; },
      last() { at('last'); return 'last'; },
      yes() { at('yes'); return true; },
      no() { at('no'); return false; },
      argument() {
        at('argument');
        Object.defineProperty(target, 'send', { value() { assert.fail('the member was read again'); } });
        return 'argument';
      },
    };
    const run = make(helper, target, initial === 'object' ? item('initial') : initial, callback => { set = callback; });
    try {
      return {trace, result: run()};
    } catch (error) {
      assert.equal(error, failure);
      return {trace, thrown: true};
    }
  }
  const load = async source => (await import('data:text/javascript,' + encodeURIComponent(source))).make;
  let checked = 0;
  for (const [order, comparison] of Object.entries(observations)) {
    for (const layout of ['array', 'field']) {
      const fixture = test => {
        const choice = `current === null || ${test} ? (helper.observed, undefined) : current.detail`;
        const array = `helper.flag ? [helper.yes(), (${choice})] : [helper.no(), (${choice})]`;
        const value = layout === 'array' ? array : `{first: helper.first(), data: ${array}, last: helper.last()}`;
        return `export function make(helper, target, initial, register) {
          let current = initial;
          register(next => { current = next; });
          return () => target.send(helper.argument(), ${value});
        }`;
      };
      const source = fixture(comparison);
      const expected = await load(source);
      if (order === 'saved') {
        const lateRead = await load(fixture(observations.reversed));
        for (const flag of [false, true]) {
          assert.notDeepEqual(observe(lateRead, undefined, flag), observe(expected, undefined, flag));
          assert.deepEqual(observe(lateRead, null, flag), observe(expected, null, flag));
        }
      }
      const input = join(root, `construction-${order}-${layout}.js`);
      writeFileSync(input, source);
      for (const opt of [0, 1, 2]) {
        const label = `construction-${order}-${layout}-O${opt}`;
        const output = join(root, label);
        const abc = output + '.abc';
        execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=24',
          `--opt-level=${opt}`, `--output=${abc}`, input]);
        execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
        const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
        const record = records.find(row => row.source_status !== 2);
        assert.ok(record?.source_complete, `${label} ${JSON.stringify(record?.source_failure)}`);
        const actual = await load(readFileSync(join(output, record.source), 'utf8'));
        for (const initial of [null, undefined, 'object']) for (const flag of [false, true]) {
          const {trace} = observe(expected, initial, flag);
          for (let fault = 0; fault <= trace.length; ++fault) {
            assert.deepEqual(observe(actual, initial, flag, fault), observe(expected, initial, flag, fault),
              `${label}/${initial}/${flag}/${fault}`);
            ++checked;
          }
        }
      }
    }
  }
  return checked;
}

async function checkNestedOperands(root) {
  const arm = '(item.current?.format(0, step) + " next=") + item.current?.format(item.current?.right - step)';
  const argument = selected => `receiver.write("range=" + (${selected}) + "; step=" + item.count)`;
  const choice = `item.current?.left < 10 ? "" : ${arm}`;
  const longer = choice.replace(' + item.current?.format(item.current?.right',
    ' + item.current?.format(2, step) + item.current?.format(item.current?.right');
  const variants = [
    ['nested-try', `try { return ${argument(choice)}; } catch (error) { return item.fail(error); }`, 'function', 0],
    ...[0, 1, 2].map(opt => ['nested-longer', `try { return ${argument(longer)}; } catch (error) { return item.fail(error); }`, 'function', opt]),
    ['nested-shared-immediate', `try { return ${argument(choice)}; } catch (error) { return item.fail(error); }`, 'function', 2],
    ['nested-await', `return await ${argument(choice)};`, 'async function', 0],
    ['nested-distinct', `try { return ${argument(choice.replace('right - step', 'right - 7'))}; } catch (error) { return item.fail(error); }`, 'function', 2],
    ['nested-straight', `try { return ${argument(arm)}; } catch (error) { return item.fail(error); }`, 'function', 2],
  ];
  async function observe(run, mode, failureIndex = -1) {
    const trace = [];
    const failure = {};
    const at = name => {
      trace.push(name);
      if (trace.length === failureIndex) throw failure;
    };
    const value = {
      get left() { at('left'); return { valueOf() { at('compare'); return mode === 'short' ? 4 : 20; } }; },
      get right() { at('right'); return { valueOf() { at('subtract'); return 12; } }; },
      get format() {
        at('inner getter');
        return function (...args) {
          assert.equal(this, value);
          at('inner call');
          return { toString() { at('add'); return args.join('-'); } };
        };
      },
    };
    const receiver = { get write() {
      at('outer getter');
      return function (input) {
        assert.equal(this, receiver);
        at('outer call');
        return input;
      };
    }};
    const item = {
      get current() {
        at('current');
        Object.defineProperty(receiver, 'write', { value() { assert.fail('the member was read again'); } });
        return mode === 'absent' ? undefined : value;
      },
      get count() { at('count'); return 3; },
      fail(error) { assert.equal(error, failure); trace.push('catch'); return failure; },
    };
    try {
      const result = await run(receiver, item);
      return { trace, result: result === failure ? 'caught' : result };
    } catch (error) {
      assert.equal(error, failure);
      return { trace, result: 'threw' };
    }
  }
  let checked = 0;
  for (const [name, body, signature, opt] of variants) {
    const source = `export ${signature} run(receiver, item) { const step = 5; ${body} }`;
    const input = join(root, name + '.js');
    const expected = (await import('data:text/javascript,' + encodeURIComponent(source))).run;
    writeFileSync(input, source);
    const output = join(root, `${name}-O${opt}`);
    const abc = output + '.abc';
    execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=12',
      `--opt-level=${opt}`, `--output=${abc}`, input]);
    execFileSync(engine, [abc, output, '--debug-artifacts', '--workers', '8', '--value-source']);
    const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
    const record = records.find(row => row.source_status !== 2);
    assert.ok(record?.source_complete, `${name}/O${opt} ${JSON.stringify(record?.source_failure)}`);
    const actual = (await import(pathToFileURL(join(output, record.source)))).run;
    for (const mode of ['absent', 'short', 'full']) {
      const normal = await observe(expected, mode);
      assert.deepEqual(await observe(actual, mode), normal);
      checked++;
      for (let fault = 1; fault <= normal.trace.length; fault++) {
        assert.deepEqual(await observe(actual, mode, fault), await observe(expected, mode, fault),
          `${name}/O${opt}/${mode}/${fault}`);
        checked++;
      }
    }
  }
  return checked;
}

function observeSharedPrefix(run, inputState, otherPresent, fault) {
  const marker = {};
  const events = [];
  const at = (site, result) => {
    events.push(site);
    if (site === fault) throw marker;
    return result;
  };
  const snapshot = {get key() { return at('saved key', 19); }};
  const input = inputState === 'missing' ? undefined : {
    get value() { return at('input value', inputState === 'nullish' ? null : 0); },
  };
  const other = otherPresent ? {
    get value() { return at('other value', undefined); },
    get items() { return at('items', {get length() { return at('length', 0); }}); },
  } : null;
  const data = {
    get first() { return at('first', 3); },
    get second() { return at('second', {get flag() { return at('flag', false); }}); },
    get third() { return at('third', {get value() { return at('third value', 5); }}); },
    get last() { return at('last', 11); },
  };
  const receiver = {
    get send() {
      return at('member', function (...args) {
        assert.equal(this, receiver);
        return at('invoke', args.map(value => value === snapshot ? 'snapshot' : value === other && other ? 'other' : value));
      });
    },
    get read() {
      return at('nested member', function (value) {
        assert.equal(this, receiver);
        assert.equal(value, snapshot);
        return at('nested invoke', value);
      });
    },
  };
  const fn = (...args) => {
    if (args.length) return at('outer invoke', args[0]);
    Object.defineProperty(receiver, 'send', {value() { assert.fail('the member was read again'); }});
    return at('save', snapshot);
  };
  const result = run(receiver, undefined, data, input, other, 7, undefined, 13, fn);
  assert.ok(result === marker || Array.isArray(result));
  return {events, result: result === marker ? 'caught marker' : result};
}

function observeCapturedArgument(setup, count, selected, fault) {
  const marker = {};
  const events = [];
  const at = (site, result) => {
    events.push(site);
    if (site === fault) throw marker;
    return result;
  };
  const candidate = index => ({
    get elapsed() {
      return at(`read ${index}`, function () {
        assert.equal(this, values[index]);
        return at(`call ${index}`, index + 1);
      });
    },
  });
  const values = Array.from({length: count}, (_, index) => candidate(index));
  const input = {get code() { return at('code', 3); }};
  const payload = {toJSON() { return at('serialize', {a: 4}); }};
  let replace;
  const receiver = {
    get report() {
      if (fault === 'replace') replace?.(null);
      return at('member', function (...args) {
        assert.equal(this, receiver);
        return at('invoke', args);
      });
    },
  };
  const result = value => {
    if (value === marker) return 'caught marker';
    if (value instanceof ReferenceError) return 'caught TDZ';
    assert.ok(Array.isArray(value));
    return value;
  };
  const early = [];
  const made = setup(receiver, payload, run => early.push(result(run(input))),
    ...values.map((value, i) => selected === i ? value : null));
  replace = made.replace;
  return {events, early, result: result((made.run ?? made)(input))};
}

async function checkPredicateKeeps(root) {
  const variants = {
    chain: '!flag.one && !flag.two && !flag.three',
    alternating: '(!flag.one && !flag.two) || !flag.three',
  };
  const observe = (make, equal, enabled, fault) => {
    const events = [];
    const failure = {};
    const at = (name, result) => {
      events.push(name);
      if (name === fault) throw failure;
      return result;
    };
    const truth = {valueOf() { assert.fail('Boolean tests must not coerce their operand'); }};
    const service = {get send() {
      return at('lookup', function (...args) { return at('call', [this === service, ...args]); });
    }};
    const flag = {};
    for (const name of ['one', 'two', 'three']) Object.defineProperty(flag, name, {get() {
      if (name === 'three')
        Object.defineProperty(service, 'send', {get() { return at('repeated lookup'); }});
      return at(name, name === enabled ? truth : 0);
    }});
    try {
      const run = make(service, 11, 23, 37, 1, equal ? 1 : 2, flag);
      return {events, returned: run()};
    } catch (error) {
      assert.equal(error, failure);
      return {events, threw: true};
    }
  };
  let checked = 0;
  for (const [name, condition] of Object.entries(variants)) {
    const source = `export function make(service, first, second, third, a, b, flag) {
      let one = flag.one, two = flag.two;
      return () => service.send(first, second, third, a === b ? 0 : ${condition} ? 0 : 200, true);
    }`;
    const input = join(root, `predicate-keep-${name}.js`);
    writeFileSync(input, source);
    const expected = (await import('data:text/javascript,' + encodeURIComponent(source))).make;
    for (const api of [12, 18]) for (const level of [0, 1, 2]) {
      const out = join(root, `predicate-keep-${name}-${api}-${level}`);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', `--target-api-version=${api}`,
        `--opt-level=${level}`, `--output=${out}.abc`, input]);
      execFileSync(engine, [`${out}.abc`, out, '--value-source']);
      const {records} = JSON.parse(readFileSync(join(out, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      assert.ok(record?.source_complete, `predicate-keep-${name}/API${api}/O${level} ${JSON.stringify(record?.source_failure)}`);
      const actual = (await import(pathToFileURL(join(out, record.source)))).make;
      for (const equal of [false, true]) for (const enabled of [undefined, 'one', 'two', 'three']) {
        for (const fault of [undefined, 'lookup', 'one', 'two', 'three', 'call']) {
          assert.deepEqual(observe(actual, equal, enabled, fault), observe(expected, equal, enabled, fault),
            `predicate-keep-${name}/API${api}/O${level} ${equal} ${enabled} ${fault}`);
          checked++;
        }
      }
    }
  }
  return checked;
}

async function checkGuardedSelectionInputs(root) {
  const variants = {
    optional: '"before " + input.id + ", value " + captured.value?.id',
    nullish: '"before " + input.id + ", value " + (captured.value ?? input.fallback)',
    twice: '"before " + captured.head.id + ", value " + captured.value?.id',
    arithmetic: '"before " + input.id + ", value " + (captured.value?.id * input.scale)',
  };
  function observe(make, mode, fault) {
    const error = {};
    const events = [];
    const at = (name, result) => {
      events.push(name);
      if (fault === name) throw error;
      return result;
    };
    const number = {valueOf() { return at('convert', 7); }};
    const item = {get id() { return at('id', mode === 'zero' ? 0 : number); },
      toString() { return at('stringify item', 'item'); }};
    const captured = {
      get head() { return at('head', item); },
      get value() { return at('value', mode === 'absent' ? null : item); },
    };
    const input = {
      get id() { return at('input', number); },
      get fallback() { return at('fallback', 19); },
      get scale() { return at('scale', 3); },
    };
    const receiver = {get send() {
      return at('member', function (value) { return at('invoke', [this === receiver, value]); });
    }};
    const classify = value => value === error ? 'fault' : value instanceof ReferenceError ? 'TDZ' : value;
    let early;
    const run = make(receiver, captured, fn => { early = classify(fn(input)); });
    events.push('initialized');
    const result = classify(run(input));
    return {events, early, result};
  }
  let checked = 0;
  for (const [name, expression] of Object.entries(variants)) {
    const source = `export function make(receiver, initial, expose) {
      function run(input) {
        try { return receiver.send(${expression}); }
        catch (error) { return error; }
      }
      expose(run);
      let captured = initial;
      return run;
    }`;
    const input = join(root, `guarded-selection-${name}.js`);
    writeFileSync(input, source);
    const expected = (await import('data:text/javascript,' + encodeURIComponent(source))).make;
    for (const api of [12, 18]) for (const level of [0, 1, 2]) {
      const out = join(root, `guarded-selection-${name}-${api}-${level}`);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', `--target-api-version=${api}`,
        `--opt-level=${level}`, `--output=${out}.abc`, input]);
      execFileSync(engine, [`${out}.abc`, out, '--value-source']);
      const {records} = JSON.parse(readFileSync(join(out, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      assert.ok(record?.source_complete, `guarded-selection-${name}/API${api}/O${level} ${JSON.stringify(record?.source_failure)}`);
      const actual = (await import(pathToFileURL(join(out, record.source)))).make;
      for (const mode of ['present', 'absent', 'zero']) {
        assert.equal(observe(actual, mode, undefined).early, 'TDZ');
        for (const fault of [undefined, 'member', 'input', 'convert', 'head', 'value', 'id', 'stringify item', 'fallback', 'scale', 'invoke']) {
          assert.deepEqual(observe(actual, mode, fault), observe(expected, mode, fault),
            `guarded-selection-${name}/API${api}/O${level} ${mode} ${fault}`);
          checked++;
        }
      }
    }
  }
  return checked;
}

async function checkGuardedSavedArguments(root) {
  const cases = [
    ['guarded', 'config.equal', 'return e;'],
    ['computed', 'config[config.method]', 'return e;'],
    ['caught', 'config.equal', 'return [e, saved?.tag];'],
  ];
  const modes = [undefined, 'lookup', 'name', 'key', 'read', 'invoke', 'later', 'replace'];
  function observe(make, stop, fault) {
    const events = [];
    const sentinel = {};
    const at = (name, result) => {
      events.push(name);
      if (fault === name) throw sentinel;
      return result;
    };
    const item = {tag: 'original', get other() { return at('later', 19); }};
    const config = {
      get equal() { return at('lookup', function (value, empty) {
        assert.equal(this, config);
        assert.equal(value, item);
        assert.equal(empty, null);
        return at('invoke', stop);
      }); },
      get method() { return at('method', 'equal'); },
      get name() { return at('name', 'first'); },
      other: 'other',
      key(name) { assert.equal(this, config); return at('key', name); },
    };
    const initial = {get first() {
      if (fault === 'replace') Object.defineProperty(config, 'equal', {value() { assert.fail('callee was reread'); }});
      return at('read', item);
    }};
    const classify = value => value === sentinel ? 'fault' : value instanceof ReferenceError ? 'TDZ' : value;
    const normalize = value => Array.isArray(value) ? [classify(value[0]), value[1]] : classify(value);
    let early;
    const run = make(config, initial, fn => { early = normalize(fn()); });
    events.push('initialized');
    return {early, result: normalize(run()), events};
  }
  let checked = 0;
  for (const [name, callee, recover] of cases) {
    const source = `export function make(config, init, expose) {
      function run(input) {
        let saved;
        try {
          if (${callee}((saved = captured[config.key(config.name)]), null)) return null;
          return saved[config.key(config.other)];
        } catch (e) { ${recover} }
      }
      expose(run);
      let captured = init;
      return run;
    }`;
    const expected = (await import('data:text/javascript,' + encodeURIComponent(source))).make;
    const input = join(root, `guarded-saved-${name}.js`);
    writeFileSync(input, source);
    for (const level of [0, 1, 2]) {
      const label = `guarded-saved-${name}-O${level}`;
      const out = join(root, label);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=24',
        `--opt-level=${level}`, `--output=${out}.abc`, input]);
      execFileSync(engine, [`${out}.abc`, out, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(out, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      assert.ok(record?.source_complete, `${label} ${JSON.stringify(record?.source_failure)}`);
      const actual = (await import(pathToFileURL(join(out, record.source)))).make;
      for (const stop of [false, true]) for (const fault of modes) {
        assert.deepEqual(observe(actual, stop, fault), observe(expected, stop, fault), `${label}/${stop}/${fault}`);
        ++checked;
      }
    }
  }
  return checked;
}

async function checkPendingInnerCallArguments(root) {
  const empty = '(helper.observed, undefined)';
  const shapes = [
    {name: 'generator-capture', generator: true, capture: true},
    {name: 'generator-parameter', generator: true, capture: false, strict: true},
    {name: 'caught-capture', generator: false, capture: true},
    {name: 'caught-parameter', generator: false, capture: false, strict: true},
  ];
  function observe(run, generator, selected, input, fault = 0) {
    const trace = [];
    const failure = new Error('injected error');
    const at = (name, value) => {
      trace.push(name);
      if (fault === trace.length) throw failure;
      return value;
    };
    const value = input === 'object' ? {get x() { return at('x', 7); }} : input;
    const helper = {
      get flag() { return at('flag', selected); },
      get first() {
        Object.defineProperty(helper, 'send', {value() { assert.fail('inner member was read again'); }});
        return at('first', 'first');
      },
      get tag() { return at('tag', 'tag'); },
      get observed() { at('discarded getter'); },
      capture(read) { assert.equal(read(), value); at('capture'); },
      fail(error) { assert.equal(error, failure); return at('catch', 'caught'); },
    };
    const methods = {
      eq: (a, b) => a === b,
      key: key => key,
      send: (first, second) => ({first, second}),
      other: () => 'other',
      outer: (tag, value) => [tag, value],
    };
    for (const [name, apply] of Object.entries(methods)) Object.defineProperty(helper, name, {
      configurable: true,
      get() {
        return at(`read ${name}`, function(...args) {
          assert.equal(this, helper);
          return at(`call ${name}`, apply(...args));
        });
      },
    });
    try {
      const result = run(helper, value);
      if (!generator) return {trace, result};
      const completion = result.next();
      assert.equal(completion.done, true);
      return {trace, result: completion.value};
    } catch (error) {
      if (error !== failure) throw error;
      return {trace, thrown: true};
    }
  }
  const load = async source => (await import('data:text/javascript,' + encodeURIComponent(source))).run;
  let checked = 0;
  for (const {name, generator, capture, strict} of shapes) {
    const value = capture ? 'current' : 'value';
    const test = strict ? `${value} === null || ${value} === ${empty}` :
      `helper.eq(${value}, null) || helper.eq(${value}, ${empty})`;
    const body = `const result = helper.flag
      ? helper.send(helper.first, ${test} ? ${empty} : ${value}[helper.key('x')]) : helper.other();
      const tag = helper.tag;
      return helper.outer(tag, result);`;
    const source = `export function${generator ? '*' : ''} run(helper, value) {
      ${capture ? 'let current = value; helper.capture(() => current);' : ''}
      ${generator ? body : `try { ${body} } catch (error) { return helper.fail(error); }`}
    }`;
    const expected = await load(source);
    const dropped = await load(source.replaceAll(empty, 'undefined'));
    assert.deepEqual(observe(dropped, generator, false, 'object'), observe(expected, generator, false, 'object'));
    assert.notDeepEqual(observe(dropped, generator, true, 'object'), observe(expected, generator, true, 'object'));
    const input = join(root, `pending-inner-${name}.js`);
    writeFileSync(input, source);
    for (const opt of [0, 1, 2]) {
      const label = `pending-inner-${name}-O${opt}`;
      const out = join(root, label);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=24',
        `--opt-level=${opt}`, `--output=${out}.abc`, input]);
      execFileSync(engine, [`${out}.abc`, out, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(out, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      assert.ok(record?.source_complete, `${label} ${JSON.stringify(record?.source_failure)}`);
      const actual = await load(readFileSync(join(out, record.source), 'utf8'));
      for (const flag of [false, true]) for (const data of [null, undefined, 'object']) {
        const {trace} = observe(expected, generator, flag, data);
        for (let fault = 0; fault <= trace.length; ++fault) {
          assert.deepEqual(observe(actual, generator, flag, data, fault), observe(expected, generator, flag, data, fault),
            `${label}/${flag}/${data}/${fault}`);
          ++checked;
        }
      }
    }
  }
  return checked;
}

async function checkNestedImportedComparisons(root) {
  const dependency = './nested-comparison-input.mjs';
  const moduleSource = 'export let data; export function setData(value) { data = value; }';
  const inputModule = join(root, dependency);
  writeFileSync(inputModule, moduleSource);
  const {setData} = await import(pathToFileURL(inputModule));
  const empty = '(api.marker, undefined)';
  const outerTest = `api.equal(data, null) || data === ${empty}`;
  const inner = `api.equal(captured, null) || api.equal(captured, ${empty}) ? ${empty} : captured[api.key("inner")]`;
  function observe(setup, setInput, capture, mode, fault) {
    const trace = [];
    const error = new Error('probe');
    const at = (event, value) => {
      trace.push(event);
      if (trace.length === fault) throw error;
      return value;
    };
    const data = {get read() {
      return at('read data method', function (item) {
        assert.equal(this, data);
        return at('invoke data method', item);
      });
    }};
    const captured = {get inner() { return at('read captured field', 23); }};
    const emit = function (value) {
      assert.equal(this, capture ? api.receiver : api);
      return at('invoke emit', value);
    };
    const api = {
      receiver: {get emit() { return at('read computed callee', emit); }},
      get emit() { return at('read named callee', emit); },
      key(name) { assert.equal(this, api); return at('lookup ' + name, name); },
      equal(a, b) { assert.equal(this, api); return at('compare', a === b); },
      get marker() {
        if (!markers++) {
          if (mode === 'drop') setInput(undefined);
          if (mode === 'restore') setInput(data);
        }
        return at('fallback getter');
      },
    };
    let markers;
    const invoke = run => {
      markers = 0;
      setInput(mode === 'null' ? null : mode === 'restore' ? undefined : data);
      try {
        return {result: run()};
      } catch (thrown) {
        if (thrown === error) return {thrown: 'probe'};
        if (thrown instanceof ReferenceError || thrown instanceof TypeError) return {thrown: thrown.name};
        throw thrown;
      }
    };
    let early;
    const run = setup(api, captured, closure => { early = invoke(closure); });
    return {trace, early, result: invoke(run)};
  }
  let checked = 0;
  for (const [name, capture, callee] of [
    ['captured', true, 'api.receiver[api.key("emit")]'],
    ['parameter', false, 'api.emit'],
  ]) {
    const call = `return ${callee}(${outerTest} ? ${empty} : data[api.key("read")](${inner}));`;
    const body = capture ? `function run() { ${call} } expose(run); let captured = input; return run;` :
      `return function run() { ${call} };`;
    const source = `import { data } from "${dependency}"; export function setup(api, ${capture ? 'input' : 'captured'}, expose) { ${body} }`;
    const load = async (text, suffix) => {
      const path = join(root, `nested-import-${name}-${suffix}.mjs`);
      writeFileSync(path, text);
      return (await import(pathToFileURL(path))).setup;
    };
    const original = await load(source, 'original');
    const reversed = await load(source.replace(`data === ${empty}`, `${empty} === data`), 'reordered');
    for (const mode of ['drop', 'restore']) {
      assert.notDeepEqual(observe(original, setData, capture, mode, 0),
        observe(reversed, setData, capture, mode, 0));
    }
    if (capture) assert.equal(observe(original, setData, capture, 'retain', 0).early.thrown, 'ReferenceError');
    const input = join(root, `nested-import-${name}.js`);
    writeFileSync(input, source);
    for (const opt of [0, 1, 2]) {
      const label = `nested-import-${name}-O${opt}`;
      const output = join(root, label);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=24',
        `--opt-level=${opt}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      assert.ok(record?.source_complete, `${label} ${JSON.stringify(record?.source_failure)}`);
      const published = join(output, record.source);
      const restoredInput = join(dirname(published), dependency);
      writeFileSync(restoredInput, moduleSource);
      const actual = (await import(pathToFileURL(published))).setup;
      const restored = (await import(pathToFileURL(restoredInput))).setData;
      for (const mode of ['retain', 'null', 'drop', 'restore']) {
        const {trace} = observe(original, setData, capture, mode, 0);
        for (let fault = 0; fault <= trace.length; ++fault) {
          assert.deepEqual(observe(actual, restored, capture, mode, fault),
            observe(original, setData, capture, mode, fault), `${label}/${mode}/${fault}`);
          ++checked;
        }
      }
    }
  }
  return checked;
}

async function checkSavedPredicatePrefixExtension(root) {
  const dependency = './predicate-prefix-input.mjs';
  const moduleSource = `export let data, logger;
    export function setInputs(value, output) { data = value; logger = output; }`;
  const inputModule = join(root, dependency);
  writeFileSync(inputModule, moduleSource);
  const {setInputs} = await import(pathToFileURL(inputModule));
  const cases = [
    {name: 'captured', capture: true, imported: true, effect: true},
    {name: 'computed-import', computed: true, imported: true, effect: true},
    {name: 'parameter', effect: false},
    {name: 'computed-capture', computed: true, capture: true, effect: false},
  ];
  function observe(build, setInputs, capture, mode, fault) {
    const trace = [];
    const failure = new Error('argument prefix');
    const at = (event, result) => {
      trace.push(event);
      if (trace.length === fault) throw failure;
      return result;
    };
    const result = {get amount() { return at('read amount', 7); }};
    const candidate = {
      get probe() {
        return at('lookup probe', function () {
          assert.equal(this, candidate);
          return at('call probe', mode === 'missing-result' ? undefined : result);
        });
      },
    };
    const input = {
      get flag() { return at('read flag', 3); },
      get item() {
        return at('read item', mode === 'null' ? null : mode === 'undefined' ? undefined : candidate);
      },
    };
    let later = false;
    const logger = {get log() {
      const method = later ? 'replacement' : 'original';
      return at('lookup logger ' + method, function (text) {
        assert.equal(this, logger);
        return at('call logger ' + method, text);
      });
    }};
    const api = {
      print: 'log', field: 'item', probe: 'probe', amount: 'amount', label: 'label',
      key(name) { assert.equal(this, api); return at('key ' + name, name); },
      prefix(key, text) {
        assert.equal(this, api);
        later = true;
        return at('prefix ' + key, text);
      },
      get eq() {
        return at('lookup eq', function (left, right) {
          assert.equal(this, api);
          return at('eq', left === right);
        });
      },
      get ne() {
        return at('lookup ne', function (left, right) {
          assert.equal(this, api);
          return at('ne', left !== right);
        });
      },
      get marker() { return at('read marker'); },
      fail(error) { assert.equal(error, failure); trace.push('catch'); return 'caught'; },
    };
    setInputs(input, logger);
    const value = capture ? build(api)(input) : build(api, input);
    return {trace, value};
  }
  let checked = 0;
  for (const optimization of [1, 2]) for (const {name, capture, computed, imported, effect} of cases) {
    const callee = computed ? 'logger[api.key(api.print)]' : 'logger.log';
    const empty = effect ? '(api.marker, undefined)' : 'undefined';
    const base = imported ? 'data' : 'input';
    const inner = `api.eq(candidate = ${base}[api.key(api.field)], null) || candidate === ${empty}
      ? ${empty} : candidate[api.key(api.probe)]()`;
    const value = `api.eq(kept = (${inner}), null) || !api.ne(kept, ${empty})
      ? ${empty} : kept[api.key(api.amount)]`;
    const argument = `api.prefix(api.key(api.label), "sample:" + input.flag + "") + ("=" + (${value}) + "!")`;
    const imports = `import { ${imported ? 'data, ' : ''}logger } from "${dependency}";`;
    const wrap = statement => {
      const body = `try { let candidate, kept; ${statement} } catch (error) { return api.fail(error); }`;
      return imports + (capture ? `export function run(api) { return function (input) { ${body} }; }` :
        `export function run(api, input) { ${body} }`);
    };
    const source = wrap(`return ${callee}(${argument});`);
    const label = `saved-predicate-prefix-${name}`;
    const input = join(root, label + '.js'), abc = join(root, label + '.abc');
    const output = join(root, label + '-O' + optimization);
    const load = async (text, filename) => {
      const path = join(root, filename);
      writeFileSync(path, text);
      return (await import(pathToFileURL(path))).run;
    };
    const original = await load(source, label + '-original.mjs');
    const moved = await load(wrap(`const value = ${argument}; return ${callee}(value);`), label + '-moved.mjs');
    assert.notDeepEqual(observe(moved, setInputs, capture, 'present', 0),
      observe(original, setInputs, capture, 'present', 0), label);
    writeFileSync(input, source);
    execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=24',
      `--opt-level=${optimization}`, `--output=${abc}`, input]);
    execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
    const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
    const record = records.find(row => row.source_status !== 2);
    assert.ok(record?.source_complete, `${label} ${JSON.stringify(record?.source_failure)}`);
    const published = join(output, record.source);
    const restoredModule = join(dirname(published), dependency);
    writeFileSync(restoredModule, moduleSource);
    const restoredInputs = (await import(pathToFileURL(restoredModule))).setInputs;
    const restored = (await import(pathToFileURL(published))).run;
    for (const mode of ['present', 'null', 'undefined', 'missing-result']) {
      const {trace} = observe(original, setInputs, capture, mode, 0);
      for (let fault = 0; fault <= trace.length; ++fault) {
        assert.deepEqual(observe(restored, restoredInputs, capture, mode, fault),
          observe(original, setInputs, capture, mode, fault), `${label}/${mode}/${fault}`);
        ++checked;
      }
    }
  }
  return checked;
}

async function checkSavedArithmeticTest(root) {
  const empty = '(api.marker, undefined)';
  const read = '(saved = row[api.key(row.name)])';
  const variants = [
    ['direct', 'api.first(row)', `api.eq(${read}, null)`],
    ['nested', 'api.join(api.join(row.a, row.b) + row.c, row.d)',
      `api.eq(${read}, null) || api.eq(saved, ${empty})`],
    ['literal', 'api.first({value: row.a, next: row.b})', `${read} == null`],
  ];
  function observe(prepare, input, decision, fault) {
    const trace = [];
    const error = new Error('probe');
    const at = (event, value) => {
      trace.push(event);
      if (trace.length === fault) throw error;
      return value;
    };
    const left = {[Symbol.toPrimitive]() { return at('coerce left', 7); }};
    const selected = {
      get method() {
        return at('read selected method', function (a, b) {
          assert.equal(this, selected);
          assert.equal(a, 2);
          assert.equal(b, 3);
          return at('invoke selected method', {[Symbol.toPrimitive]() {
            return at('coerce right', 5);
          }});
        });
      },
    };
    const row = {
      get name() {
        Object.defineProperty(api, 'compare', {
          get() {
            return at('read later compare', function (value, right) {
              assert.equal(this, api);
              assert.equal(right, undefined);
              return at(['compare later', value], decision === 'second');
            });
          },
        });
        return at('name', 'value');
      },
      get value() { return at('selected value', input === 'object' ? selected : input); },
      get method() { return at('method name', 'method'); },
      get a() { return at('earlier a', 1); },
      get b() { return at('earlier b', 2); },
      get c() { return at('earlier c', 3); },
      get d() { return at('earlier d', 4); },
      get x() { return at('x', 2); },
      get y() { return at('y', 3); },
    };
    const api = {
      get compare() {
        return at('read first compare', function (value, right) {
          assert.equal(this, api);
          assert.equal(right, null);
          return at(['compare first', value], decision === 'first');
        });
      },
      first() { assert.equal(this, api); return at('earlier call', left); },
      join(a, b) { assert.equal(this, api); return at('join', a + b); },
      key(name) { assert.equal(this, api); return at('lookup ' + name, name); },
      eq(value, other) { assert.equal(this, api); return at('equality', value === other); },
      get marker() { return at('fallback getter'); },
      done(value) { assert.equal(this, api); return at('read saved result', value); },
      missed() { assert.equal(this, api); return at('missed', 'missed'); },
    };
    try {
      return {trace, result: prepare(api)(row)};
    } catch (thrown) {
      if (thrown !== error && !(thrown instanceof TypeError)) throw thrown;
      return {trace, thrown: thrown === error ? 'probe' : 'TypeError'};
    }
  }
  let checked = 0;
  for (const [name, left, test] of variants) {
    const choice = `(${test} ? ${empty} : saved[api.key(row.method)](row.x, row.y))`;
    const source = `export function prepare(api) { return function run(row) {
      let saved, result;
      if (!api.compare((result = ${left} + ${choice}), null) && !api.compare(result, ${empty}))
        return api.done(result);
      return api.missed();
    }; }`;
    const original = (await import('data:text/javascript,' + encodeURIComponent(source))).prepare;
    const input = join(root, `saved-arithmetic-${name}.js`);
    writeFileSync(input, source);
    for (const opt of [0, 1, 2]) {
      const label = `saved-arithmetic-${name}-O${opt}`;
      const output = join(root, label);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=24',
        `--opt-level=${opt}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      assert.ok(record?.source_complete, `${label} ${JSON.stringify(record?.source_failure)}`);
      const actual = (await import(pathToFileURL(join(output, record.source)))).prepare;
      for (const selected of [null, undefined, 'object']) for (const decision of ['first', 'second', 'neither']) {
        const {trace} = observe(original, selected, decision, 0);
        assert.equal(trace[0], 'read first compare');
        for (let fault = 0; fault <= trace.length; ++fault) {
          assert.deepEqual(observe(actual, selected, decision, fault), observe(original, selected, decision, fault),
            `${label}/${selected}/${decision}/${fault}`);
          ++checked;
        }
      }
    }
  }
  return checked;
}

async function checkSavedPredicateArguments(root) {
  const left = '(config.equal((a = captured[config.key(config.name)]), null) || a === (config.hole, undefined) ? (config.hole, undefined) : a[config.key(config.other)])';
  const right = '(config.equal((b = captured[config.key(config.next)]), null) || config.equal(b, (config.hole, undefined)) ? (config.hole, undefined) : b[config.key(config.other)])';
  const call = `config.outer(config.before + ${left}, ${right})`;
  const variants = {
    pair: `return ${call};`,
    retained: `const result = ${call}; return [result, a, b];`,
  };
  function observe(make, stop, fault) {
    const trace = [];
    const marker = {};
    const at = (site, value) => {
      trace.push(site);
      if (site === fault) throw marker;
      return value;
    };
    const one = {tag: 'one', get tail() { return at('left value', 2); }};
    const two = {tag: 'two', get tail() { return at('right value', 3); }};
    const before = {[Symbol.toPrimitive]() { return at('coerce left', 7); }};
    let initialized = false;
    const config = {
      name: 'first', next: 'second', other: 'tail',
      get outer() {
        return at('outer getter', function (a, b) {
          assert.equal(this, config);
          return at('outer call', [a, b]);
        });
      },
      get before() {
        if (initialized && fault === 'replace') Object.defineProperty(config, 'outer', {
          value() { assert.fail('outer member was read after its argument'); }
        });
        return at('earlier operand', before);
      },
      get equal() {
        return at('equality getter', function (value, empty) {
          assert.equal(this, config);
          assert.ok(value === one || value === two);
          return at(`compare ${value.tag} with ${empty}`, empty === null && stop === value.tag);
        });
      },
      get hole() { return at('undefined operand'); },
      key(name) { assert.equal(this, config); return at(`key ${name}`, name); },
    };
    const initial = {
      get first() { return at('left getter', one); },
      get second() { return at('right getter', two); },
    };
    const classify = value => value === marker ? 'fault' : value instanceof ReferenceError ? 'TDZ' :
      value === one || value === two ? value.tag : Array.isArray(value) ? value.map(classify) : value;
    let early;
    const run = make(config, initial, fn => { early = classify(fn()); });
    initialized = true;
    trace.push('initialized');
    return {early, result: classify(run()), trace};
  }
  let checked = 0;
  for (const [name, body] of Object.entries(variants)) {
    const source = `export function make(config, init, expose) {
      function run(input) { let a, b; try { ${body} } catch (e) { return e; } }
      expose(run);
      let captured = init;
      return run;
    }`;
    const expected = (await import('data:text/javascript,' + encodeURIComponent(source))).make;
    const input = join(root, `saved-predicate-${name}.js`);
    writeFileSync(input, source);
    for (const level of [0, 1, 2]) {
      const out = join(root, `saved-predicate-${name}-O${level}`);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=24',
        `--opt-level=${level}`, `--output=${out}.abc`, input]);
      execFileSync(engine, [`${out}.abc`, out, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(out, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      assert.ok(record?.source_complete, `${name}/O${level} ${JSON.stringify(record?.source_failure)}`);
      const actual = (await import(pathToFileURL(join(out, record.source)))).make;
      for (const stop of ['none', 'one', 'two']) {
        assert.equal(observe(actual, stop).early, 'TDZ');
        for (const fault of [undefined, 'replace', ...new Set(observe(expected, stop).trace)]) {
          assert.deepEqual(observe(actual, stop, fault), observe(expected, stop, fault),
            `${name}/O${level}/${stop}/${fault}`);
          ++checked;
        }
      }
    }
  }
  return checked;
}

async function checkCapturedArguments(root) {
  const cases = [
    {name: 'capturedLet', count: 2},
    {name: 'capturedConst', count: 2, declaration: 'const'},
    {name: 'capturedFour', count: 4},
    {name: 'capturedMutable', count: 2, mutable: true},
    {name: 'capturedEarly', count: 2, early: true},
  ];
  let checked = 0;
  for (const {name, count, declaration = 'let', mutable = false, early = false} of cases) {
    const names = Array.from({length: count}, (_, index) => `cell${index}`);
    const parameters = names.map((_, index) => `value${index}`);
    const cells = names.map((cell, index) => `${declaration} ${cell} = ${parameters[index]};`).join('\n');
    const selection = names.reduceRight((next, cell) => `${cell} ? ${cell}.elapsed() : ${next}`, '"0"');
    const fixture = `export function setup(receiver, payload, expose, ${parameters.join(', ')}) {
      ${early ? 'expose(run);' : ''}
      ${cells}
      ${declaration} body = payload;
      function run(input) {
        try {
          return receiver.report(${selection}, "event", "api", input.code, JSON.stringify(body), "", "");
        } catch (error) { return error; }
      }
      ${mutable ? 'return {run, replace(value) { cell0 = value; }};' : 'return run;'}
    }`;
    const expected = (await import('data:text/javascript,' + encodeURIComponent(fixture))).setup;
    const input = join(root, name + '.js');
    writeFileSync(input, fixture);
    for (const api of [12, 18]) for (const opt of [0, 1, 2]) {
      const label = `${name}-API${api}-O${opt}`;
      const output = join(root, label);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', `--target-api-version=${api}`,
        `--opt-level=${opt}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--value-source']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      if (early && record?.source_status === 3) {
        assert.equal(record.executable, false, label);
        assert.deepEqual(observeCapturedArgument(expected, count, 0).early, ['caught TDZ'], label);
        continue;
      }
      assert.ok(record?.source_complete, `${label} ${JSON.stringify(record?.source_failure)}`);
      const actual = (await import(pathToFileURL(join(output, record.source)))).setup;
      for (let selected = 0; selected <= count; ++selected) {
        for (const fault of [undefined, 'member', 'code', 'serialize', 'invoke', 'replace',
          ...names.flatMap((_, i) => [`read ${i}`, `call ${i}`])]) {
          assert.deepEqual(observeCapturedArgument(actual, count, selected, fault),
            observeCapturedArgument(expected, count, selected, fault), `${label}/${selected}/${fault}`);
          ++checked;
        }
      }
    }
  }
  return checked;
}

async function observeTransports(run, absent, selected, fault) {
  const marker = {};
  const token = {};
  const events = [];
  const at = (site, value) => {
    events.push(site);
    if (site === fault) throw marker;
    return value;
  };
  const receiver = {
    get resize() {
      return at('read member', function (argument) {
        assert.equal(this, receiver);
        return at('member call', argument);
      });
    },
  };
  function Size(...values) {
    assert.equal(new.target, Size);
    at('constructor', undefined);
    events.push(values.map(value => value === token ? 'token' :
      value && typeof value === 'object' ? 'object' : value));
    Object.defineProperty(this, 'value', {get() { return at('read result', 3); }});
  }
  const left = {
    get size() { return at('left', token); },
    get map() {
      return at('read map', function (callback) {
        assert.equal(this, left);
        at('map call');
        return callback();
      });
    },
  };
  const right = {get size() {
    Object.defineProperty(receiver, 'resize', {value() { assert.fail('callee was read again'); }});
    return at('right', 2);
  }};
  const data = {
    get key() { return at('key', 'resize'); },
    get size() { return at('data', 5); },
    get before() { return at('before', token); },
    get after() { return at('after', 7); },
    get value() { return at('closure', token); },
  };
  const last = {get size() { return at('last', 11); }};
  const flag = {get selected() { return at('predicate', selected); }};
  try {
    const result = await run(receiver, Size, data, absent === 'left' ? undefined : left,
      absent === 'right' ? null : right, last, flag, () => at('finally'));
    return { events, result: result === marker ? 'caught marker' : result && typeof result === 'object' ? 'instance' : result };
  } catch (error) {
    assert.equal(error, marker);
    return { events, result: 'escaped marker' };
  }
}

function observe(resize, selected, size, amount, scale, fault) {
  const events = [];
  const exception = new Error('sentinel');
  const at = (site, result) => {
    events.push(site);
    if (site === fault) throw exception;
    return result;
  };
  const receiver = {};
  Object.defineProperty(receiver, 'resize', {
    configurable: true,
    get() {
      return at('member', function (argument) {
        assert.equal(this, receiver);
        return at('invoke', argument);
      });
    },
  });
  const flag = {get selected() { return at('selected', selected); }};
  const model = {
    get size() { return at('size', size); },
    get label() {
      Object.defineProperty(receiver, 'resize', {
        get: () => assert.fail('the argument replaced the member before it was read'),
      });
      return at('label', size === null ? null : {
        [Symbol.toPrimitive]() { return at('coerce-label', String(size)); },
      });
    },
  };
  const state = {get model() { return at('model', size === undefined ? undefined : model); }};
  const defaults = {
    get amount() { return at('amount', amount); },
    get scale() { return at('scale', scale); },
  };
  const left = () => {
    Object.defineProperty(receiver, 'resize', {
      get: () => assert.fail('the argument replaced the member before it was read'),
    });
    return at('left', {[Symbol.toPrimitive]() { return at('coerce-left', 2); }});
  };
  const right = () => at('right', {[Symbol.toPrimitive]() { return at('coerce-right', 4); }});
  try {
    return {events, result: resize(receiver, flag, state, defaults, left, right)};
  } catch (error) {
    assert.equal(error, exception);
    return {events, threw: true};
  }
}

async function checkNestedReferenceJointOperands(root) {
  const operands = '(x.thread()?.replies ?? d) + (x.thread()?.allReplies ?? d)';
  const variants = {
    nested: `return x.outer(x.open() ? x.number.convert(${operands}) : {params: []});`,
    reversed: `return x.outer(!x.open() ? {params: []} : x.number.convert(${operands}));`,
    distinct: 'return x.outer(x.open() ? x.number.convert((x.first?.replies ?? d) + (x.second?.allReplies ?? d)) : {params: []});',
    precomputed: `const value = ${operands}; return x.outer(x.open() ? x.number.convert(value) : {params: []});`,
    direct: `return x.number.convert(${operands});`,
  };
  const observe = (run, open, pair, fault) => {
    const events = [];
    const error = new Error('operand');
    const event = (name, value) => {
      events.push(name);
      if (name === fault) throw error;
      return value;
    };
    const thread = {
      get replies() { return event('left', pair[0]); },
      get allReplies() {
        const value = pair[1] === 4 ? {valueOf() { return event('coerce', 4); }} : pair[1];
        return event('right', value);
      },
    };
    let reads = 0;
    let useReplacement = false;
    const next = () => {
      useReplacement = true;
      return event('thread', pair[reads++] === 'missing' ? undefined : thread);
    };
    const number = {get convert() {
      const replacement = useReplacement;
      event('inner lookup');
      return function (value) {
        assert.equal(this, number);
        return event(replacement ? 'replacement' : 'inner call', value);
      };
    }};
    const x = {
      get first() { return next(); }, get second() { return next(); }, thread: next,
      open() { return event('decision', open); },
      get number() { return event('number', number); },
      get outer() {
        event('outer lookup');
        return function (value) { assert.equal(this, x); return event('outer call', value); };
      },
    };
    try { return {events, result: run(x, 7)}; }
    catch (caught) { assert.equal(caught, error); return {events, threw: true}; }
  };
  let checked = 0;
  for (const [name, body] of Object.entries(variants)) {
    const text = `export function run(x, d) { ${body} }`;
    const {run: original} = await import('data:text/javascript,' + encodeURIComponent(text));
    const input = join(root, 'joint-reference-' + name + '.js');
    writeFileSync(input, text);
    for (const api of [12, 24]) for (const opt of [0, 1, 2]) {
      const label = `joint-reference-${name}-${api}-O${opt}`;
      const output = join(root, label), abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', `--target-api-version=${api}`,
        `--opt-level=${opt}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      assert.ok(record?.source_complete, `${label} ${JSON.stringify(record?.source_failure)}`);
      const {run: recovered} = await import(pathToFileURL(join(output, record.source)));
      for (const open of [true, false]) for (const pair of [[3, 4], [0, 0], [null, 'missing'], ['missing', undefined]]) {
        for (const fault of [undefined, 'outer lookup', 'decision', 'number', 'inner lookup', 'thread',
          'left', 'right', 'coerce', 'inner call', 'outer call']) {
          assert.deepEqual(observe(recovered, open, pair, fault), observe(original, open, pair, fault),
            `${label}/${open}/${pair}/${fault}`);
          ++checked;
        }
      }
    }
  }
  return checked;
}

async function checkReferenceBeforeCyclicAncestry(root) {
  const choice = `host.eq((input = source[host.key(host.source)]), null)
    || host.eq(input, (host.hole, undefined))
    ? (host.hole, undefined) : input[host.key(host.method)](() => host.callback(source))`;
  const selection = inline => inline
    ? `const selected = !host.compare((chosen = (${choice})), null)
        || !host.compare(chosen, (host.hole, undefined)) ? false : chosen;`
    : `chosen = (${choice});
       const selected = !host.compare(chosen, null)
        || !host.compare(chosen, (host.hole, undefined)) ? false : chosen;`;
  const sourceFor = (guards, inline) => `export function run(host, source) {
    let input, chosen;
    while (host.next()) {
      if (host.enter) {
        ${selection(inline)}
        if (${guards} || !selected) return false;
        break;
      } else if (host.alternative) {
        if (host.stop()) return false;
      } else break;
    }
    return host.yes();
  }`;
  const observe = (run, mode, fault) => {
    const trace = [];
    const failure = new Error('reference ancestry probe');
    const step = (event, value) => {
      trace.push(event);
      if (trace.length === fault) throw failure;
      return value;
    };
    const input = {get read() {
      step('method lookup');
      return function (callback) {
        assert.equal(this, input);
        step('method invocation');
        return callback();
      };
    }};
    let choiceRead = false;
    const source = {get item() {
      choiceRead = true;
      return step('selected input', mode === 'null' ? null : mode === 'undefined' ? undefined : input);
    }};
    let rounds = 0;
    const host = {
      get source() { return step('source key', 'item'); },
      get method() { return step('method key', 'read'); },
      get hole() { return step('before undefined'); },
      get enter() { return step('enter', mode !== 'alternative'); },
      get alternative() { return step('alternative', true); },
      next() { return step('next', rounds++ < 2); },
      stop() { return step('stop', rounds === 2); },
      key(key) { return step('compute key', key); },
      eq(left, right) { return step('test nullish', left === right); },
      callback(arg) { assert.equal(arg, source); return step('callback', mode === 'falsy' ? 0 : 7); },
      get compare() {
        const side = choiceRead ? 'after input' : 'before input';
        step(['lookup compare', side]);
        return function (value, bound) {
          assert.equal(this, host);
          return step(['compare', value, bound, side], mode !== 'decline');
        };
      },
      skip(index) { return step(['skip', index], mode === 'skip' && index === 0); },
      yes() { return step('done', true); },
    };
    try { return {trace, value: run(host, source)}; }
    catch (error) { assert.equal(error, failure); return {trace, threw: true}; }
  };
  let checked = 0;
  for (const [name, guards, inline] of [
    ['single-guard', 'host.skip(0)', true],
    ['multiple-guards', 'host.skip(0) || host.skip(1)', true],
    ['saved-before-reference', 'host.skip(0)', false],
  ]) {
    const text = sourceFor(guards, inline);
    const {run: original} = await import('data:text/javascript,' + encodeURIComponent(text));
    const source = join(root, `reference-ancestry-${name}.js`);
    writeFileSync(source, text);
    for (const opt of [0, 1, 2]) {
      const label = `reference-ancestry-${name}-O${opt}`;
      const output = join(root, label), abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=24',
        `--opt-level=${opt}`, `--output=${abc}`, source]);
      execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      assert.ok(record?.source_complete, `${label} ${JSON.stringify(record?.source_failure)}`);
      const {run: recovered} = await import(pathToFileURL(join(output, record.source)));
      for (const mode of ['present', 'null', 'undefined', 'falsy', 'decline', 'skip', 'alternative']) {
        const {trace} = observe(original, mode);
        for (let fault = 0; fault <= trace.length; ++fault) {
          assert.deepEqual(observe(recovered, mode, fault), observe(original, mode, fault),
            `${label}/${mode}/${fault}`);
          ++checked;
        }
      }
    }
  }
  return checked;
}

async function checkSavedLiteralFieldArguments(root) {
  const selected = `!host.compare((saved = source[host.key(host.input)]), null)
    || !host.compare(saved, (host.hole, undefined))
    ? (host.hole, undefined) : saved[host.key(host.item)]`;
  const nested = key => `host[host.key(host.sendKey)](source[host.key(host.prev)], {
    first: source[host.key(host.next)], nested: {${key}: (${selected})}, last: source[host.key(host.last)]
  })`;
  const cases = [
    {name: 'single-field', call: `host.send({part: (${selected})})`},
    {name: 'nested-fields', call: nested('part'), capture: true},
    {name: 'key-available', call: nested('[key]'), before: 'const key = host.key(host.field);'},
    {name: 'key-in-prefix', call: nested('[host.key(host.field)]'), refuses: true},
  ];
  function observe(run, capture, mode, fault) {
    const events = [];
    const failure = new Error('literal field probe');
    const at = (name, value) => {
      events.push(name);
      if (events.length === fault) throw failure;
      return value;
    };
    const payload = {get item() { return at('selected value', 7); }};
    const source = {
      get input() { return at('input', mode === 'null' ? null : mode === 'undefined' ? undefined : payload); },
      get prev() { return at('earlier argument', 1); },
      get next() { return at('earlier field', 2); },
      get last() { return at('later field', 3); },
    };
    const host = {
      input: 'input', item: 'item', sendKey: 'send', prev: 'prev', next: 'next', last: 'last', field: 'part',
      get hole() { return at('before undefined'); },
      get compare() {
        at('comparison lookup');
        return function (value, bound) {
          assert.equal(this, host);
          return at(['comparison', bound], value !== bound);
        };
      },
      get send() {
        at('send lookup');
        return function (...args) {
          assert.equal(this, host);
          return at('send', args);
        };
      },
      key(key) { assert.equal(this, host); return at(['key', key], key); },
      fail(error) { assert.equal(error, failure); events.push('catch'); return 'caught'; },
    };
    const body = capture ? run(host, source) : () => run(host, source);
    return {events, value: body()};
  }
  let checked = 0;
  for (const {name, call, before = '', capture = false, refuses = false} of cases) {
    const body = `let saved; try { ${before} return ${call}; } catch (error) { return host.fail(error); }`;
    const text = `export function run(host, source) { ${capture ? `return function execute() { ${body} };` : body} }`;
    const load = source => import('data:text/javascript,' + encodeURIComponent(source));
    const {run: original} = await load(text);
    const input = join(root, `field-arguments-${name}.js`);
    writeFileSync(input, text);
    for (const opt of [0, 1, 2]) {
      const label = `field-arguments-${name}-O${opt}`;
      const output = join(root, label), abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=24',
        `--opt-level=${opt}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      if (refuses) {
        // A retained value prefix cannot supply its own earlier computed key.
        assert.equal(record?.source_status, 3, label);
        continue;
      }
      assert.ok(record?.source_complete, `${label} ${JSON.stringify(record?.source_failure)}`);
      const {run: recovered} = await load(readFileSync(join(output, record.source), 'utf8'));
      for (const mode of ['present', 'null', 'undefined']) {
        const {events} = observe(original, capture, mode);
        for (let fault = 0; fault <= events.length; ++fault) {
          assert.deepEqual(observe(recovered, capture, mode, fault), observe(original, capture, mode, fault),
            `${label}/${mode}/${fault}`);
          ++checked;
        }
      }
    }
  }
  return checked;
}

async function checkLiteralLogicalOperands(root) {
  const inArm = args => `
    let t = 0;
    try {
      t = data[0];
      t = valid ? read() : host.send(${args});
      return t?.value;
    } catch (e) { return t; }`;
  const variants = {
    chained: inArm('"a" + (data[0] ?? 0) + "b" + (data[1] ?? 0) + "c", data[0] ?? 0'),
    repeated: inArm('"a" + (data[0] ?? 0) + "b" + (data[0] ?? 0) + "c", data[1] ?? 0'),
    separate: inArm('"a" + (data[0] ?? 0), "b" + (data[1] ?? 0), data[0] ?? 0'),
    array: 'return host.send([data?.[0]] ?? [read()]);',
    object: 'return host.send({value: data?.[0]} ?? {value: read()});',
    nested: 'return host.send([{value: data?.[0]}] ?? [read()]);',
    split: 'return host.send([data?.[0], data?.[1]] ?? [read()]);',
    and: 'return host.send([data?.[0]] && [read()]);',
    or: 'return host.send([data?.[0]] || [read()]);',
    nullable: 'return host.send((valid ? [data?.[0]] : null) ?? [read()]);',
    direct: 'return host.send([data?.[0]]);',
    precomputed: 'const saved = [data?.[0]]; return host.send(saved ?? [read()]);',
    observed: 'const saved = [data?.[0]]; read(saved); return host.send(saved ?? [read()]);',
  };
  function observe(run, available, valid, fault) {
    const events = [];
    const error = new Error('argument');
    const event = (name, value) => {
      events.push(name);
      if (name === fault) throw error;
      return value;
    };
    let replacement = false;
    let retained;
    const data = available ? {
      get 0() { replacement = true; return event('first', 0); },
      get 1() { return event('second', null); },
    } : undefined;
    function read(...args) {
      if (!args.length) return event('fallback', 7);
      retained = args[0];
      return event('observe');
    }
    const host = {get send() {
      event('lookup');
      const selected = replacement ? 'replacement' : 'original';
      return function (value) {
        assert.equal(this, host);
        return event('call', {selected, value, same: value === retained});
      };
    }};
    try { return {events, result: run(host, data, read, valid)}; }
    catch (caught) { assert.equal(caught, error); return {events, threw: true}; }
  }
  let checked = 0;
  for (const [name, body] of Object.entries(variants)) {
    const source = `export function run(host, data, read, valid) { ${body} }`;
    const {run: original} = await import('data:text/javascript,' + encodeURIComponent(source));
    const input = join(root, 'literal-logical-' + name + '.js');
    writeFileSync(input, source);
    for (const api of [17, 24]) for (const opt of [0, 1, 2]) {
      const label = `literal-logical-${name}-${api}-O${opt}`;
      const output = join(root, label), abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', `--target-api-version=${api}`,
        `--opt-level=${opt}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const row = records.find(record => record.source_status !== 2);
      assert.ok(row?.source_complete, `${label} ${JSON.stringify(row?.source_failure)}`);
      const {run: emitted} = await import(pathToFileURL(join(output, row.source)));
      for (const available of [true, false]) for (const valid of [true, false]) {
        for (const fault of [undefined, 'lookup', 'first', 'second', 'observe', 'fallback', 'call']) {
          assert.deepEqual(observe(emitted, available, valid, fault), observe(original, available, valid, fault),
            `${label}/${available}/${valid}/${fault}`);
          ++checked;
        }
      }
    }
  }
  return checked;
}

const root = mkdtempSync(join(tmpdir(), 'abcd-conditional-argument-'));
try {
  let checked = 0;
  for (const [name, expression] of Object.entries(selectedArguments)) {
    const fixture = `export ${name === 'awaited' ? 'async ' : ''}function resize(receiver, Size, data, left, right, last, flag, finish) {
      try { return ${expression}; } catch (error) { return error; }
      ${name === 'finalized' ? 'finally { finish(); }' : ''}
    }`;
    const expected = (await import('data:text/javascript,' + encodeURIComponent(fixture))).resize;
    const input = join(root, name + '.js');
    writeFileSync(input, fixture);
    for (const api of [12, 18]) for (const opt of [0, 1, 2]) {
      const output = join(root, `${name}-API${api}-O${opt}`);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', `--target-api-version=${api}`,
        `--opt-level=${opt}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--value-source']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json')));
      const record = records.find(row => row.source_status !== 2);
      const label = `${name}/API${api}/O${opt}`;
      assert.ok(record?.source_complete, `${label} ${JSON.stringify(record?.source_failure)}`);
      const actual = (await import(pathToFileURL(join(output, record.source)))).resize;
      for (const absent of [null, 'left', 'right']) for (const selected of [true, false]) {
        for (const fault of [null, 'read member', 'key', 'before', 'left', 'read map', 'map call',
          'closure', 'predicate', 'right', 'data', 'last', 'after', 'constructor', 'read result', 'member call', 'finally']) {
          const observed = await observeTransports(actual, absent, selected, fault);
          const reference = await observeTransports(expected, absent, selected, fault);
          // The pinned Ark frontend protects its copied finalizer on both
          // returns. A throwing finalizer also reaches the catch return and
          // the exceptional finalizer, as observed on API12/18 O0/O2 ABC.
          if (name === 'finalized' && fault === 'finally') reference.events.push('finally', 'finally');
          assert.deepEqual(observed, reference, `${label}/${absent}/${selected}/${fault}`);
          ++checked;
        }
      }
    }
  }
  for (const [name, expression] of Object.entries(sharedPrefixes)) {
    const fixture = `export function run(receiver, Size, data, input, other, selected, value, first, fn) {
      try { return ${expression}; } catch (error) { return error; }
    }`;
    const expected = (await import('data:text/javascript,' + encodeURIComponent(fixture))).run;
    const input = join(root, name + '.js');
    writeFileSync(input, fixture);
    const opts = name === 'sharedDefaults' || name === 'repeatedDefaults' ? [1, 2] : [0, 1, 2];
    for (const api of [12, 18]) for (const opt of opts) {
      const label = `${name}-API${api}-O${opt}`;
      const output = join(root, label);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', `--target-api-version=${api}`,
        `--opt-level=${opt}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--value-source']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json')));
      const record = records.find(row => row.source_status !== 2);
      assert.ok(record?.source_complete, `${label} ${JSON.stringify(record?.source_failure)}`);
      const actual = (await import(pathToFileURL(join(output, record.source)))).run;
      for (const inputState of ['missing', 'nullish', 'present']) for (const otherPresent of [false, true]) {
        for (const fault of [null, 'member', 'save', 'saved key', 'input value', 'other value', 'items',
          'length', 'first', 'second', 'flag', 'third', 'third value', 'last', 'nested member',
          'nested invoke', 'invoke', 'outer invoke']) {
          assert.deepEqual(observeSharedPrefix(actual, inputState, otherPresent, fault),
            observeSharedPrefix(expected, inputState, otherPresent, fault),
            `${label}/${inputState}/${otherPresent}/${fault}`);
          ++checked;
        }
      }
    }
  }
  const faults = [null, 'member', 'selected', 'left', 'right', 'coerce-left', 'coerce-right',
    'model', 'label', 'coerce-label', 'size', 'amount', 'scale', 'invoke'];
  for (const [name, expression] of Object.entries(variants)) {
    const fixture = `export function resize(receiver, flag, state, defaults, left, right) {
      return ${expression};
    }`;
    const expected = (await import('data:text/javascript,' + encodeURIComponent(fixture))).resize;
    const input = join(root, name + '.js');
    writeFileSync(input, fixture);
    for (const opt of [0, 1, 2]) {
      const output = join(root, `${name}-O${opt}`);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=ts', '--target-api-version=18',
        `--opt-level=${opt}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--value-source']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      assert.ok(record?.source_complete, `${name}/O${opt} ${JSON.stringify(record?.source_failure)}`);
      const actual = (await import(pathToFileURL(join(output, record.source)))).resize;
      for (const selected of [true, false]) for (const size of [undefined, null, 0, 2]) {
        for (const amount of [undefined, -0, 3]) for (const scale of [undefined, -0, 5]) {
          for (const fault of faults) {
            assert.deepEqual(observe(actual, selected, size, amount, scale, fault),
              observe(expected, selected, size, amount, scale, fault), `${name}/O${opt}/${fault}`);
            ++checked;
          }
        }
      }
    }
  }
  checked += await checkCapturedArguments(root);
  checked += await checkGuardedSelectionInputs(root);
  checked += await checkGuardedSavedArguments(root);
  checked += await checkPendingInnerCallArguments(root);
  const savedArithmeticTest = await checkSavedArithmeticTest(root);
  checked += savedArithmeticTest;
  const nestedImportedComparisons = await checkNestedImportedComparisons(root);
  checked += nestedImportedComparisons;
  const savedPredicatePrefixExtensions = await checkSavedPredicatePrefixExtension(root);
  checked += savedPredicatePrefixExtensions;
  checked += await checkSavedPredicateArguments(root);
  checked += await checkRetainedCallCompletions(root);
  const {savedPredicateComparisons, earlierComparisons, nestedComparisons, strictComparisons} =
    await checkMemberArgumentPredicatePrefixes(root);
  checked += savedPredicateComparisons + earlierComparisons + nestedComparisons + strictComparisons;
  checked += await checkPredicateKeeps(root);
  checked += await checkNestedPredicateKeeps(root);
  checked += await checkConstructionConditionSnapshots(root);
  checked += await checkNestedOperands(root);
  checked += await checkAccessorFallback(root);
  checked += await checkNestedReferenceJointOperands(root);
  checked += await checkReferenceBeforeCyclicAncestry(root);
  checked += await checkSavedLiteralFieldArguments(root);
  checked += await checkLiteralLogicalOperands(root);
  console.log(JSON.stringify({checked, savedArithmeticTest, nestedImportedComparisons, savedPredicatePrefixExtensions, savedPredicateComparisons,
    earlierComparisons, nestedComparisons, strictComparisons}));
} finally {
  rmSync(root, {recursive: true, force: true});
}
