// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const [engine, compiler, mode] = process.argv.slice(2);
const work = mkdtempSync(join(process.cwd(), 'abcd-phased-literal-predicates-'));
const fixtures = [
  ['nested_object', 'receiver?.a?.set', '{data: {items: []}}'],
  ['nested_array', 'receiver.set', '[{data: {items: []}}]'],
  ['field_effect', 'receiver.set', '{data: {items: mark()}}'],
  ['retained_argument', 'receiver?.a?.set', 'input'],
];
const load = async source => (await import(`data:text/javascript,${encodeURIComponent(source)}`)).run;

async function observe(run, absent, fault, replace) {
  const events = [];
  const token = {};
  const event = (label, value) => {
    events.push(label);
    if (label === fault) throw token;
    return value;
  };
  const set = target => function (value) {
    assert.equal(this, target);
    return event('set', value);
  };
  const child = {get set() { return event('get set', set(child)); }};
  const receiver = {
    get a() { return event('receiver.a', absent === 'receiver.a' ? null : child); },
    get set() { return event('get set', set(receiver)); },
  };
  const result = {
    get get() {
      return event('get result.get', function () {
        assert.equal(this, result);
        return event('result.get', 17);
      });
    },
  };
  const builder = {
    get build() {
      return event('get build', function (input) {
        assert.equal(this, builder);
        event(`build ${JSON.stringify(input)}`);
        return {
          get result() { return event('build.result', absent === 'result' ? undefined : result); },
        };
      });
    },
  };
  const maker = {
    get make() {
      return event('get make', function () {
        assert.equal(this, maker);
        return event('make', builder);
      });
    },
  };
  const data = absent === 'data' ? null : {
    get a() {
      if (replace) for (const target of [child, receiver]) {
        Object.defineProperty(target, 'set', {value: () => event('replacement set', -1)});
      }
      return event('data.a', absent === 'data.a' ? undefined : maker);
    },
  };
  const mark = () => {
    if (replace) Object.defineProperty(builder, 'build', {value: () => event('replacement build', {})});
    return event('mark', ['marked']);
  };
  const value = await run(absent === 'receiver' ? undefined : receiver, data, 29, mark, {data: {items: []}});
  if (value === token) return {events, error: 'original exception'};
  if (value instanceof Error) return {events, error: value.name};
  return {events, value};
}

function observeSavedPredicate(run, input, failure, replace) {
  const events = [];
  const token = {};
  const event = (name, value) => {
    events.push(name);
    if (name === failure) throw token;
    return value;
  };
  const owner = {
    get member() {
      return event('get member', function(first, payload) {
        assert.equal(this, owner);
        return event('member', {first, payload});
      });
    },
    get before() { return event('before', 11); },
    get after() { return event('after', 13); },
  };
  const child = {get value() { return event('value', input === 'truthy' ? 17 : 0); }};
  const config = input === 'absent' ? null : input === 'undefined' ? undefined : {
    get child() {
      if (replace) Object.defineProperty(owner, 'member', {value() { return event('replacement'); }});
      return event('child', input === 'null-child' ? null : input === 'undefined-child' ? undefined : child);
    },
  };
  try {
    const result = run(owner, 9, config, 19, 23, error => {
      assert.equal(error, token);
      return event('caught', error);
    });
    return {events, result: result === token ? 'caught' : result};
  } catch (error) {
    assert.equal(error, token);
    return {events, result: 'propagated'};
  }
}

async function recoverSavedPredicate(input, name, level, complete = true) {
  const output = join(work, `${name}-O${level}`);
  const abc = output + '.abc';
  execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=18',
    `--opt-level=${level}`, `--output=${abc}`, input]);
  execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
  const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
  const record = records.find(row => row.source_status !== 2);
  assert.equal(record?.source_complete, complete, `${name}/O${level}: ${JSON.stringify(record?.source_failure)}`);
  if (!complete) {
    assert.equal(record.source_status, 5, JSON.stringify(record.source_failure));
    const text = readFileSync(join(output, record.approximate_source), 'utf8');
    assert.match(text, /Reflect\.apply/);
    return await load(text);
  }
  return await load(readFileSync(join(output, record.source), 'utf8'));
}

async function checkSelectedFieldReferences() {
  const chosen = `guard ? literalMath.PI : literalMath.max(
      literalNumbers.parse(input?.level ?? "4", 10) + cap,
      literalMath.abs(hooks.amount(input) - cap) + limit)`;
  const variants = {
    selectedFirst: `{grade: ${chosen}, notes: input.notes}`,
    selectedBetween: `{notes: input.notes, grade: ${chosen}, count: hooks.count(input)}`,
    independentArgument: chosen,
  };
  const observe = (run, guard, level, fault) => {
    const marker = {};
    const events = [];
    const step = (name, result) => {
      events.push(name);
      if (name === fault) throw marker;
      return result;
    };
    const install = (name, value) => {
      const descriptor = Object.getOwnPropertyDescriptor(globalThis, name);
      Object.defineProperty(globalThis, name, {configurable: true, value});
      return () => {
        if (descriptor) Object.defineProperty(globalThis, name, descriptor);
        else delete globalThis[name];
      };
    };
    const math = {
      get PI() { return step('constant', Math.PI); },
      get max() { return step('lookup max', function (a, b) {
        assert.equal(this, math);
        return step('max', Math.max(a, b));
      }); },
      get abs() { return step('lookup abs', function (x) {
        assert.equal(this, math);
        return step('abs', Math.abs(x));
      }); },
    };
    const parser = {get parse() { return step('lookup parse', function (text, radix) {
      assert.equal(this, parser);
      return step('parse', Number.parseInt(text, radix));
    }); }};
    const input = {
      get level() {
        // The first lookup must retain the original method and receiver.
        Object.defineProperty(math, 'max', {value: () => step('replacement', -1)});
        return step('level', level);
      },
      get notes() { return step('notes', 'memo'); },
    };
    const hooks = {
      get send() { return step('lookup send', function (result) {
        assert.equal(this, hooks);
        return step('send', result);
      }); },
      amount: () => step('amount', -3),
      count: () => step('count', 1),
    };
    const restoreMath = install('literalMath', math);
    const restoreParser = install('literalNumbers', parser);
    try {
      const result = run(hooks, input, guard, 7, 2);
      return {events, result: result === marker ? 'caught' : result};
    } finally {
      restoreParser();
      restoreMath();
    }
  };
  let comparisons = 0;
  for (const [name, arg] of Object.entries(variants)) {
    const source = `export function run(hooks, input, guard, limit, cap) {
      try { return hooks.send(${arg}); } catch (error) { return error; }
    }`;
    const original = await load(source);
    const input = join(work, name + '.js');
    writeFileSync(input, source);
    for (const opt of [0, 1, 2]) {
      const output = await recoverSavedPredicate(input, name, opt);
      for (const guard of [false, true]) for (const value of [undefined, '6']) {
        const normal = observe(original, guard, value);
        for (const fault of [undefined, ...new Set(normal.events)]) {
          assert.deepEqual(observe(output, guard, value, fault),
            observe(original, guard, value, fault), `${name} O${opt}/${fault}`);
          ++comparisons;
        }
      }
    }
  }
  console.log(`${comparisons} selected field Reference comparisons`);
}

async function checkNormalParallelCopies() {
  const variants = [
    ['saved', [1, 2], '(!(config !== null && config !== void 0) || !((saved = config.child) !== null) || !(saved !== void 0) ? void 0 : saved.value) || no'],
    ['optional', [0, 1, 2], 'config?.child?.value || no'],
  ];
  let comparisons = 0;
  for (const [name, levels, value] of variants) {
    const source = `export function run(owner, first, config, yes, no, fail) {
      let saved, ok;
      return owner.member(${value});
    }`;
    const input = join(work, name + '.js');
    writeFileSync(input, source);
    const original = await load(source);
    for (const level of levels) {
      const recovered = await recoverSavedPredicate(input, name, level);
      for (const input of ['absent', 'undefined', 'null-child', 'undefined-child', 'falsy', 'truthy']) {
        for (const replace of [false, true]) {
          const {events, result} = observeSavedPredicate(original, input, undefined, replace);
          assert.equal(events.filter(event => event === 'child').length, Number(!['absent', 'undefined'].includes(input)));
          assert.equal(events.includes('replacement'), false);
          assert.equal(result.first, input === 'truthy' ? 17 : 23);
          for (const failure of [undefined, ...events]) {
            assert.deepEqual(observeSavedPredicate(recovered, input, failure, replace),
              observeSavedPredicate(original, input, failure, replace), `${name}/O${level}/${input}/${replace}/${failure}`);
            ++comparisons;
          }
        }
      }
    }
  }
  console.log(`Normal parallel copies: ${comparisons} behavioral comparisons`);
}

function observeArmCopies(run, scenario, fault, replace, object) {
  const events = [];
  const token = {};
  const event = (name, result) => {
    events.push(name);
    if (name === fault) throw token;
    return result;
  };
  const owner = {get member() {
    return event('member getter', function(value) {
      assert.equal(this, owner);
      return event('original member', value);
    });
  }};
  const outer = scenario === 'no outer' ? null : {get child() {
    return event('outer child', scenario === 'no outer child' ? undefined : {get value() {
      return event('outer value', 1);
    }});
  }};
  const guard = {get truth() { return event('guard', scenario !== 'guard false'); }};
  const inner = scenario === 'no inner' ? null : {get child() {
    if (replace) Object.defineProperty(owner, 'member', {
      value() { return event('replacement member', -1); },
    });
    return event('inner child', scenario === 'no inner child' ? null : {get value() {
      return event('inner value', 7);
    }});
  }};
  const effects = {
    get prefix() {
      return event('prefix', object ? 2 : {
        [Symbol.toPrimitive]() { return event('prefix conversion', 2); },
      });
    },
    get suffix() { return event('suffix', 3); },
  };
  try { return {events, result: run(owner, outer, inner, guard, effects, 13)}; }
  catch (error) { assert.equal(error, token); return {events, result: 'threw'}; }
}

async function checkConstructionArmCopies() {
  const outer = '((outer !== null && outer !== void 0) && ((saved = outer.child) !== null) && saved !== void 0 ? saved.value : void 0)';
  const inner = '((inner !== null && inner !== void 0) && ((second = inner.child) !== null) && second !== void 0 ? second.value : no)';
  const variants = [
    ['sum', outer, `effects.prefix + ${inner} + effects.suffix`, false],
    ['object', 'outer?.child?.value', `{before: effects.prefix, value: ${inner}, after: effects.suffix}`, true],
    ['nested-object', 'outer?.child?.value', `{before: effects.prefix, value: inner ? {selected: ${inner}} : no, after: effects.suffix}`, true],
    ['optional', 'outer?.child?.value', 'effects.prefix + (inner?.child?.value || no) + effects.suffix', false],
  ];
  let comparisons = 0;
  for (const [name, condition, arm, object] of variants) {
    const source = `export function run(owner, outer, inner, guard, effects, no) {
      let saved, second;
      return owner.member((${condition} && guard.truth) ? ${arm} : no);
    }`;
    const input = join(work, name + '.js');
    writeFileSync(input, source);
    const original = await load(source);
    for (const level of [0, 1, 2]) {
      const recovered = await recoverSavedPredicate(input, name, level);
      for (const scenario of ['no outer', 'no outer child', 'guard false', 'no inner', 'no inner child', 'present']) {
        for (const replace of [false, true]) {
          const {events} = observeArmCopies(original, scenario, undefined, replace, object);
          assert.equal(events[0], 'member getter');
          assert.equal(events.at(-1), 'original member');
          assert.equal(events.filter(event => event === 'inner child').length,
            Number(scenario === 'no inner child' || scenario === 'present'));
          if (!object && scenario === 'present')
            assert.ok(events.indexOf('inner value') < events.indexOf('prefix conversion'));
          for (const fault of [undefined, ...events]) {
            assert.deepEqual(observeArmCopies(recovered, scenario, fault, replace, object),
              observeArmCopies(original, scenario, fault, replace, object), `${name}/O${level}/${scenario}/${fault}`);
            ++comparisons;
          }
        }
      }
    }
  }
  console.log(`Parallel copies inside construction arms: ${comparisons} behavioral comparisons`);
}

function observeRetainedObject(run, outerPresent, innerState, fault, replace, keys) {
  const events = [];
  const token = {};
  const event = (name, result) => {
    events.push(name);
    if (name === fault) throw token;
    return result;
  };
  const owner = {get send() {
    return event('send getter', function(value) {
      assert.equal(this, owner);
      return event('send call', value);
    });
  }};
  const builder = {get build() {
    return event('build getter', function(prior, later) {
      assert.equal(this, builder);
      assert.deepEqual(Object.keys(prior), keys);
      return event('build call', [prior, later]);
    });
  }};
  const outer = outerPresent ? {get child() {
    return event('outer child', {get value() { return event('outer value', 9); }});
  }} : null;
  const inner = innerState === 'absent' ? null : {get child() {
    if (replace) {
      Object.defineProperty(owner, 'send', {value() { return event('replacement send'); }});
      Object.defineProperty(builder, 'build', {value() { return event('replacement build'); }});
    }
    return event('inner child', {get value() {
      return event('inner value', innerState === 'zero' ? 0 : 7);
    }});
  }};
  const effects = {
    get before() { return event('first field', 1); },
    get end() { return event('last field', 2); },
    get first() { return event('enclosing field', 3); },
  };
  try { return {events, result: run(owner, builder, outer, inner, effects, 13)}; }
  catch (error) { assert.equal(error, token); return {events, result: 'threw'}; }
}

async function checkRetainedObjects() {
  const prior = '{first: effects.before, choice: outer?.child?.value, done: effects.end}';
  const later = '{selection: inner?.child?.value || no}';
  const nested = input => `return owner.send({at: effects.first, item: builder.build(${input}, ${later})});`;
  const variants = [
    ['before-call', `const prior = ${prior}; ${nested('prior')}`, true],
    ['direct', `const prior = ${prior}; return builder.build(prior, {selection:
      ((inner !== null && inner !== void 0) && ((second = inner.child) !== null) && second !== void 0 ? second.value : no)});`, true],
    ['inside-call', nested(prior), true],
    ['partial-time', `const prior = {first: effects.before}; ${nested('(prior.choice = outer?.child?.value, prior)')}`, false],
  ];
  let comparisons = 0;
  for (const [name, contents, complete] of variants) {
    const source = `export function run(owner, builder, outer, inner, effects, no) {
      let second;
      ${contents}
    }`;
    const input = join(work, name + '.js');
    writeFileSync(input, source);
    const original = await load(source);
    for (const level of [0, 1, 2]) {
      const recovered = await recoverSavedPredicate(input, name, level, complete);
      const keys = name === 'partial-time' ? ['first', 'choice'] : ['first', 'choice', 'done'];
      for (const outerPresent of [false, true]) {
        for (const innerState of ['absent', 'zero', 'present']) {
          for (const replace of [false, true]) {
            const {events} = observeRetainedObject(original, outerPresent, innerState, undefined, replace, keys);
            assert.equal(events[0], name === 'inside-call' ? 'send getter' : 'first field');
            assert.equal(events.filter(event => event === 'build getter').length, 1);
            assert.ok(events.includes('build call') && !events.includes('replacement build'));
            if (name !== 'direct') assert.ok(events.includes('send call') && !events.includes('replacement send'));
            for (const fault of [undefined, ...events]) {
              assert.deepEqual(observeRetainedObject(recovered, outerPresent, innerState, fault, replace, keys),
                observeRetainedObject(original, outerPresent, innerState, fault, replace, keys), `${name}/O${level}/${innerState}/${fault}`);
              ++comparisons;
            }
          }
        }
      }
    }
  }
  console.log(`Retained object arguments: ${comparisons} behavioral comparisons`);
}

function observeChildConstruction(run, outerPresent, innerState, fault, replace) {
  const events = [];
  const token = {};
  const event = (name, value) => {
    events.push(name);
    if (name === fault) throw token;
    return value;
  };
  const a = {}, b = {}, holder = {};
  const member = (receiver, name, label) => Object.defineProperty(receiver, name, {
    configurable: true,
    get() {
      return event(`get ${label}`, function(...args) {
        assert.equal(this, receiver);
        return event(label, args);
      });
    },
  });
  const overwrite = (receiver, name) => Object.defineProperty(receiver, name, {
    value() { return event(`replaced ${name}`); },
  });
  member(a, 'build', 'head'); member(b, 'build', 'tail');
  member(holder, 'format', 'format'); member(holder, 'first', 'first'); member(holder, 'next', 'next');
  const outer = outerPresent ? {
    get child() {
      if (replace) overwrite(a, 'build');
      return event('outer child', {get value() { return event('outer value', 4); }});
    },
    get end() { return event('outer end', 8); },
  } : undefined;
  const inner = innerState === 'absent' ? null : {get child() {
    if (replace) {
      overwrite(b, 'build');
      overwrite(holder, 'format');
    }
    return event('inner child', innerState === 'missing' ? undefined : {
      get value() { return event('inner value', 9); },
    });
  }};
  const effects = {};
  for (const [index, key] of ['start', 'before', 'mid', 'tail', 'end'].entries())
    Object.defineProperty(effects, key, {get() { return event(key, index + 1); }});
  const consume = (row, last) => event('consume', {row, last, keys: [Object.keys(row), Object.keys(row.item)]});
  try { return {events, result: run(a, b, outer, inner, holder, effects, 13, consume)}; }
  catch (error) { assert.equal(error, token); return {events, result: 'threw'}; }
}

async function checkChildConstruction() {
  const saved = '(!(outer !== null && outer !== void 0) || !((first = outer.child) !== null) || !(first !== void 0) ? void 0 : first.value) || no';
  const native = 'outer?.child?.value || no';
  const later = 'b.build(holder.format(inner?.child?.value || no))';
  const variants = [
    ['saved-nested', [1, 2], saved, `before: effects.before, value: ${later}`],
    ['saved-member', [1, 2], saved, 'before: holder.first(effects.before), part: holder.next(effects.mid), value: b.build(holder.format(inner?.child?.value || no), effects.tail)'],
    ['native-nested', [0, 1, 2], native, `before: effects.before, value: ${later}`],
  ];
  let comparisons = 0;
  for (const [name, levels, head, fields] of variants) {
    const source = `export function run(a, b, outer, inner, holder, effects, no, consume) {
      let first;
      const row = {start: effects.start, head: a.build(${head}), item: {${fields}}, end: effects.end};
      return consume(row, outer?.end || no);
    }`;
    const input = join(work, name + '.js');
    writeFileSync(input, source);
    const original = await load(source);
    for (const level of levels) {
      const recovered = await recoverSavedPredicate(input, name, level);
      for (const outerPresent of [false, true]) {
        for (const innerState of ['absent', 'missing', 'present']) {
          for (const replace of [false, true]) {
            const {events} = observeChildConstruction(original, outerPresent, innerState, undefined, replace);
            assert.equal(events[0], 'start');
            assert.ok(events.indexOf('head') < events.indexOf('before'));
            assert.ok(events.indexOf('format') < events.indexOf('tail'));
            assert.ok(events.indexOf('tail') < events.indexOf('end'));
            assert.ok(!events.some(event => event.startsWith('replaced ')));
            for (const fault of [undefined, ...new Set(events)]) {
              assert.deepEqual(observeChildConstruction(recovered, outerPresent, innerState, fault, replace),
                observeChildConstruction(original, outerPresent, innerState, fault, replace),
                `${name}/O${level}/${innerState}/${fault}`);
              ++comparisons;
            }
          }
        }
      }
    }
  }
  console.log(`Child construction intervals: ${comparisons} behavioral comparisons`);
}

function observeCopySuffix(run, scenario, fault, replace) {
  const events = [];
  const token = {};
  const event = (name, value) => {
    events.push(name);
    if (name === fault) throw token;
    return value;
  };
  const owner = {get member() {
    return event('member getter', function(...args) {
      assert.equal(this, owner);
      return event('original member', args);
    });
  }};
  const actual = scenario === 'no property' ? null : {get value() {
    return event('suffix value', scenario === 'zero' ? 0 : 7);
  }};
  const data = scenario === 'no data' ? null : new Proxy({}, {
    get(target, key) { return event(`lookup ${String(key)}`, actual); },
  });
  const inner = scenario === 'no key base' ? undefined : {get child() {
    if (replace) Object.defineProperty(owner, 'member', {value() { return event('replacement member'); }});
    return event('key child', scenario === 'no key child' ? null : {
      get key() {
        return event('computed key', {[Symbol.toPrimitive]() { return event('convert key', 'x'); }});
      },
    });
  }};
  const wrap = (...args) => event('wrapper', args);
  try { return {events, result: run(owner, wrap, data, inner, 19)}; }
  catch (error) { assert.equal(error, token); return {events, result: 'threw'}; }
}

async function checkParallelCopySuffix() {
  const checked = '((inner !== null && inner !== void 0) && ((saved = inner.child) !== null) && saved !== void 0 ? saved.key : void 0)';
  const computed = key => `((data !== null && data !== void 0) && ((got = data[${key}]) !== null) && got !== void 0 ? got.value : void 0)`;
  const variants = [
    ['checked-key', computed(checked)],
    ['wrapped-key', `wrap(${computed('inner?.child?.key')}, 11)`],
    ['optional-key', 'wrap(data?.[inner?.child?.key]?.value, 11)'],
  ];
  let comparisons = 0;
  for (const [name, value] of variants) {
    const source = `export function run(owner, wrap, data, inner, no) {
      let saved, got;
      return owner.member(${value}, 13);
    }`;
    const input = join(work, name + '.js');
    writeFileSync(input, source);
    const original = await load(source);
    for (const level of [0, 1, 2]) {
      const recovered = await recoverSavedPredicate(input, name, level);
      for (const scenario of ['no data', 'no key base', 'no key child', 'no property', 'zero', 'present']) {
        for (const replace of [false, true]) {
          const {events} = observeCopySuffix(original, scenario, undefined, replace);
          assert.equal(events[0], 'member getter');
          assert.equal(events.at(-1), 'original member');
          assert.equal(events.filter(e => e.startsWith('lookup ')).length, Number(scenario !== 'no data'));
          if (scenario === 'no data') assert.ok(!events.includes('key child'));
          if (events.includes('convert key')) assert.ok(events.indexOf('convert key') < events.indexOf('lookup x'));
          for (const fault of [undefined, ...events]) {
            assert.deepEqual(observeCopySuffix(recovered, scenario, fault, replace),
              observeCopySuffix(original, scenario, fault, replace), `${name}/O${level}/${scenario}/${fault}`);
            ++comparisons;
          }
        }
      }
    }
  }
  console.log(`Parallel copies after nested selections: ${comparisons} behavioral comparisons`);
}

function observeEnclosingReference(run, input, fault, replace) {
  const events = [];
  const token = {};
  const event = (label, result) => {
    events.push(label);
    if (label === fault) throw token;
    return result;
  };
  const replacement = () => event('replacement');
  const owner = {get member() {
    return event('get member', function (arg) {
      assert.equal(this, owner);
      return event('call member', arg);
    });
  }};
  const inner = {get method() {
    return event('get method', function (arg) {
      assert.equal(this, inner);
      return event('call method', arg ?? 17);
    });
  }};
  const result = {get item() { return event('get item', 29); }};
  const child = {get read() {
    return event('get read', function () {
      assert.equal(this, child);
      return event('call read', result);
    });
  }};
  const config = {get child() {
    if (replace) {
      Object.defineProperty(owner, 'member', {value: replacement});
      Object.defineProperty(inner, 'method', {value: replacement});
    }
    return event('get child', input === 'present' ? child : input === 'null-child' ? null : undefined);
  }};
  const key = {[Symbol.toPrimitive]() { return event('to key', 'item'); }};
  try {
    return {events, value: run(owner, inner, input === 'absent' ? null : config, key, () => event('extra', 31))};
  } catch (error) {
    assert.equal(error, token);
    return {events, threw: true};
  }
}

function observeSavedArguments(run, enabled, flag, fault) {
  const events = [];
  const token = {};
  function note(name) {
    events.push(name);
    if (name === fault) throw token;
  }
  let version = 'original';
  const api = {get send() {
    note('lookup');
    const selected = version;
    return function (...args) {
      assert.equal(this, api);
      note(selected);
      return args;
    };
  }};
  function read(n) {
    note(`read ${n}`);
    if (n === 1) version = 'replacement';
    return n * 10;
  }
  try { return {result: run(api, read, enabled, flag), events}; }
  catch (error) { assert.equal(error, token); return {events, threw: true}; }
}

async function checkSavedArguments() {
  const variants = [
    ['one', 'const saved = read(1); result = api.send(flag ? 5 : 6, saved);', ['read 1', 'lookup', 'replacement']],
    ['two', 'const one = read(1), two = read(2); result = api.send(flag ? {items: []} : {ids: []}, one, two);',
      ['read 1', 'read 2', 'lookup', 'replacement']],
    ['later', 'result = api.send(flag ? 5 : 6, read(1));', ['lookup', 'read 1', 'original']],
    ['earlier', 'result = api.send(read(1), flag ? 5 : 6);', ['lookup', 'read 1', 'original']],
  ];
  let comparisons = 0;
  for (const [name, body, order] of variants) {
    const source = `export function run(api, read, enabled, flag) {
      let result;
      if (enabled) { ${body} } else result = 0;
      return result;
    }`;
    const file = join(work, `saved-${name}.js`);
    writeFileSync(file, source);
    const original = await load(source);
    for (const level of [0, 1, 2]) {
      const recovered = await recoverSavedPredicate(file, `saved-${name}`, level);
      for (const enabled of [false, true]) for (const flag of [false, true]) {
        const expected = enabled ? order : [];
        assert.deepEqual(observeSavedArguments(original, enabled, flag).events, expected);
        for (const fault of [undefined, ...expected]) {
          assert.deepEqual(observeSavedArguments(recovered, enabled, flag, fault),
            observeSavedArguments(original, enabled, flag, fault), `${name}/O${level}/${enabled}/${flag}/${fault}`);
          ++comparisons;
        }
      }
    }
  }
  console.log(`${comparisons} saved argument comparisons`);
}

async function checkEnclosingReferences() {
  await checkSavedArguments();
  const predicate = '((value !== null && value !== void 0) && ((saved = value.child) !== null) && saved !== void 0 ? saved.read()[index] : void 0)';
  const call = `inner.method(${predicate})`;
  const variants = [
    ['field', `{field: ${call}, extra: trace()}`],
    ['nested', `{field: {value: ${call}}}`],
    ['direct', call],
  ];
  let comparisons = 0;
  for (const [name, arg] of variants) {
    const source = `export function run(owner, inner, value, index, trace) {
      let saved;
      return owner.member(${arg});
    }`;
    const file = join(work, name + '.js');
    writeFileSync(file, source);
    const original = await load(source);
    for (const level of [0, 1, 2]) {
      const recovered = await recoverSavedPredicate(file, name, level);
      for (const input of ['absent', 'null-child', 'undefined-child', 'present']) {
        for (const replace of [false, true]) {
          const {events, value} = observeEnclosingReference(original, input, undefined, replace);
          const reads = input === 'absent' ? [] : ['get child'];
          if (input === 'present') reads.push('get read', 'call read', 'to key', 'get item');
          assert.deepEqual(events, ['get member', 'get method', ...reads, 'call method',
            ...(name === 'field' ? ['extra'] : []), 'call member']);
          const selected = input === 'present' ? 29 : 17;
          assert.deepEqual(value, name === 'field' ? {field: selected, extra: 31} :
            name === 'nested' ? {field: {value: selected}} : selected);
          for (const failure of [undefined, ...events]) {
            assert.deepEqual(observeEnclosingReference(recovered, input, failure, replace),
              observeEnclosingReference(original, input, failure, replace), `${name}/O${level}/${input}/${replace}/${failure}`);
            ++comparisons;
          }
        }
      }
    }
  }
  console.log(`Enclosing references: ${comparisons} behavioral comparisons`);
}

async function observeForwardedPredicate(run, choose, value, fault, replace) {
  const events = [];
  const token = {};
  const step = (label, result) => {
    events.push(label);
    if (label === fault) throw token;
    return result;
  };
  const owner = {get member() {
    return step('lookup', function (argument) {
      assert.equal(this, owner);
      return step('call', argument);
    });
  }};
  const data = (name, leaf) => ({get detail() {
    return step(`${name} detail`, leaf === 'missing' ? null : {get value() {
      if (replace) Object.defineProperty(owner, 'member', {value: () => step('replacement')});
      return step(`${name} value`, leaf);
    }});
  }});
  const a = value === 'absent' ? null : data('a', value);
  const b = data('b', value);
  try {
    const result = await run(owner, a, b, choose, error => {
      assert.equal(error, token);
      return step('catch', 'caught');
    });
    return {events, result};
  } catch (error) {
    assert.equal(error, token);
    return {events, result: 'threw'};
  }
}

function observeChain(run, choose, values, failure) {
  const events = [];
  const token = {};
  const api = {f(key) {
    assert.equal(this, api);
    events.push(key);
    if (key === failure) throw token;
    return values[events.length - 1];
  }};
  try { return {result: run(choose, api), events}; }
  catch (error) { assert.equal(error, token); return {events, threw: true}; }
}

async function checkForwardedChains() {
  const yes = 'api.f(0) && api.f(1) && api.f(2)';
  const no = 'api.f(3) && api.f(4) && api.f(5)';
  let comparisons = 0;
  for (const [name, body] of [
    ['chain', `return choose ? ${yes} : ${no};`],
    ['assigned', `let result; if (choose) result = ${yes}; else result = ${no}; return result;`],
    ['opposite', `return choose ? ${yes.replaceAll('&&', '||')} : ${no};`],
  ]) {
    const source = `export function run(choose, api) { ${body} }`;
    const input = join(work, name + '.js');
    writeFileSync(input, source);
    const original = await load(source);
    for (const level of [0, 1, 2]) {
      const recovered = await recoverSavedPredicate(input, name, level);
      for (const choose of [false, true]) {
        for (const values of [[0, 1, 2], [1, '', 3], [1, 2, {}], [null, false, 0]]) {
          const {events} = observeChain(original, choose, values);
          for (const failure of [undefined, ...events]) {
            assert.deepEqual(observeChain(recovered, choose, values, failure),
              observeChain(original, choose, values, failure), `${name}/O${level}/${choose}/${failure}`);
            ++comparisons;
          }
        }
      }
    }
  }
  console.log(`${comparisons} forwarded chain comparisons`);
}

async function checkForwardedPredicates() {
  await checkForwardedChains();
  const first = 'choose ? a?.detail?.value || "" : ""';
  const variants = [
    ['direct', 'async ', `return await owner.member(${first});`],
    ['branch', 'async ', `return await owner.member((${first}) ? 1 : 0);`],
    ['nested', '', `try {
      return owner.member({outer: {field: (choose ? a?.detail?.value || "" : b?.detail?.value || "") ? 1 : 0}});
    } catch (e) { return hook(e); }`],
  ];
  let comparisons = 0;
  for (const [name, prefix, body] of variants) {
    const source = `export ${prefix}function run(owner, a, b, choose, hook) { ${body} }`;
    const file = join(work, name + '.js');
    writeFileSync(file, source);
    const original = await load(source);
    // O2 exposes the retained phi edge read that follows the first predicate.
    const recovered = await recoverSavedPredicate(file, name, 2);
    for (const choose of [false, true]) for (const value of ['absent', 'missing', null, '', 0, 'ready']) {
      for (const replace of [false, true]) {
        const {events, result} = await observeForwardedPredicate(original, choose, value, undefined, replace);
        const base = choose ? 'a' : name === 'nested' ? 'b' : undefined;
        const reads = !base || (base === 'a' && value === 'absent') ? [] :
          value === 'missing' ? [`${base} detail`] : [`${base} detail`, `${base} value`];
        assert.deepEqual(events, ['lookup', ...reads, 'call']);
        const selected = reads.length === 2 && value ? value : '';
        const flag = selected ? 1 : 0;
        assert.deepEqual(result, name === 'nested' ? {outer: {field: flag}} : name === 'branch' ? flag : selected);
        for (const failure of [undefined, ...events]) {
          assert.deepEqual(await observeForwardedPredicate(recovered, choose, value, failure, replace),
            await observeForwardedPredicate(original, choose, value, failure, replace), `${name}/${choose}/${value}/${replace}/${failure}`);
          ++comparisons;
        }
      }
    }
  }
  console.log(`Forwarded predicates of later selections: ${comparisons} behavioral comparisons`);
}

async function checkSavedPredicates() {
  // In these predicates one incoming edge carries both the test value and
  // the saved property. Skipping that edge must skip the getter as well.
  const present = '(config !== null && config !== void 0)';
  const save = '((saved = config.child) !== null)';
  const variants = [
    ['compared', [0, 1, 2], `(((${present} && ${save}) === false) || (saved === void 0) ? no : (saved.value ? yes : no))`],
    ['saved', [1, 2], `(ok = ${present}, ok = ok && ${save}, ok = ok && (saved !== void 0), ok && saved.value ? yes : no)`],
  ];
  let comparisons = 0;
  for (const [name, levels, predicate] of variants) {
    const source = `export function run(owner, first, config, yes, no, fail) {
      let saved, ok;
      try { return owner.member(first, {before: owner.before, selection: ${predicate}, after: owner.after}); }
      catch (error) { return fail(error); }
    }`;
    const input = join(work, name + '.js');
    writeFileSync(input, source);
    const original = await load(source);
    for (const level of levels) {
      const recovered = await recoverSavedPredicate(input, name, level);
      for (const input of ['absent', 'undefined', 'null-child', 'undefined-child', 'falsy', 'truthy']) {
        for (const replace of [false, true]) {
          const {events, result} = observeSavedPredicate(original, input, undefined, replace);
          assert.equal(events.filter(name => name === 'child').length, Number(!['absent', 'undefined'].includes(input)));
          assert.equal(events.includes('replacement'), false);
          assert.equal(result.payload.selection, input === 'truthy' ? 19 : 23);
          for (const failure of [undefined, ...events]) {
            assert.deepEqual(observeSavedPredicate(recovered, input, failure, replace),
              observeSavedPredicate(original, input, failure, replace), `${name}/O${level}/${input}/${replace}/${failure}`);
            ++comparisons;
          }
        }
      }
    }
  }
  console.log(`Saved predicates and parallel copies: ${comparisons} behavioral comparisons`);
}

async function checkLiteralPredicates() {
  let comparisons = 0;
  for (const [name, callee, literal] of fixtures) {
    const source = `export async function run(receiver, data, fallback, mark, input) {
      try { return ${callee}(Boolean(data?.a?.make().build(${literal}).result?.get()) || fallback); }
      catch (error) { return error; }
    }`;
    const file = join(work, name + '.js');
    writeFileSync(file, source);
    const original = await load(source);
    for (const opt of [0, 1, 2]) {
      const output = join(work, `${name}-O${opt}`);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=17',
        `--record-name=${name}`, `--opt-level=${opt}`, `--output=${abc}`, file]);
      execFileSync(engine, [abc, output, '--value-source', '--debug-artifacts', '--workers', '8']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      assert.equal(record?.source_complete, true, `${name}/O${opt}: ${JSON.stringify(record?.source_failure)}`);
      const recovered = await load(readFileSync(join(output, record.source), 'utf8'));
      for (const absent of [null, 'receiver', 'receiver.a', 'data', 'data.a', 'result']) {
        for (const replace of [false, true]) {
          const control = await observe(original, absent, undefined, replace);
          assert.ok(control.events.every(label => !label.startsWith('replacement')));
          if (absent === 'data' || absent === 'data.a') {
            assert.equal(control.value, 29);
            assert.ok(!control.events.includes('get build'));
          }
          if ((absent === 'receiver' || absent === 'receiver.a') && callee.startsWith('receiver?.')) {
            assert.equal(control.value, undefined);
            assert.ok(!control.events.includes('data.a'));
          }
          for (const fault of [undefined, ...new Set(control.events)]) {
            assert.deepEqual(await observe(recovered, absent, fault, replace),
              await observe(original, absent, fault, replace), `${name}/O${opt}/${absent}/${replace}/${fault}`);
            ++comparisons;
          }
        }
      }
    }
  }
  console.log(`Phased literal predicates: ${comparisons} behavioral comparisons`);
}

try {
  if (mode === 'saved-predicate') await checkSavedPredicates();
  else if (mode === 'normal-parallel') await checkNormalParallelCopies();
  else if (mode === 'construction-arm-copies') await checkConstructionArmCopies();
  else if (mode === 'retained-objects') await checkRetainedObjects();
  else if (mode === 'child-construction') await checkChildConstruction();
  else if (mode === 'parallel-copy-suffix') await checkParallelCopySuffix();
  else if (mode === 'enclosing-references') await checkEnclosingReferences();
  else if (mode === 'forwarded-predicates') await checkForwardedPredicates();
  else {
    await checkSelectedFieldReferences();
    await checkLiteralPredicates();
  }
} finally {
  rmSync(work, {recursive: true, force: true});
}
