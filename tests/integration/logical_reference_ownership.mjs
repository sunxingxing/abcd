// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {dirname, join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, compiler, buildDirectory] = process.argv.slice(2);
const root = mkdtempSync(join(buildDirectory, 'abcd-logical-reference-ownership-'));
const chained = `chain.add('left', state.first?.head ?? '0').add('right', state.table?.[key]?.selected?.code ?? '1')`;
const guardedBase = 'state.chainHead || state.chainTail';
const guardedSpine = `(${guardedBase})?.add('guarded first', key).add('second', state.lookupKey) || 'fallback'`;
const selectedCode = 'state.table?.entry?.selected?.code';
const modeModule = `export default { kind: 'head', code: 'ok' };`;
const variants = {
  completedReference: `
    const left = state.lookupKey, right = state.active;
    const saved = chain.add('prior', left ?? 0, key, right ?? 0, select('inner'));
    return target.emit(left ?? 1, right ?? 2, saved, key);`,
  completedReferenceThroughConversion: `
    const left = state.lookupKey, right = state.active;
    const saved = chain.add('prior', left ?? 0, key, right ?? 0, select('inner'));
    return target.emit(left ?? 1, right ?? 2, String(saved), key);`,
  completedReferenceBeforeJoin: `
    const left = state.lookupKey, right = state.active;
    const saved = chain.add('prior', left ?? 0, key, right ?? 0, select('inner'));
    if (state.enabled) select('between calls');
    return target.emit(left ?? 1, right ?? 2, saved, key);`,
  nestedReference: `
    const left = state.lookupKey, right = state.active;
    return target.emit(left ?? 1, right ?? 2,
      chain.add('inner', left ?? 0, key, right ?? 0, select('inner')), key);`,
  chained: `return target.emit(${chained});`,
  chainedField: `return {output: target.emit(${chained}), handler: () => state};`,
  guardedMemberSpine: `return target.emit(${guardedSpine}, key);`,
  guardedComputedSpine: `return target.emit(${guardedSpine.replace('?.add', '?.[state.methodKey]')}, key);`,
  guardedObservedSpine: `const saved = ${guardedBase}; select(saved);
    return target.emit(${guardedSpine.replace(`(${guardedBase})`, 'saved')}, key);`,
  chainedThree: `return target.emit(${chained}.add('tail', state.last?.label ?? '2'));`,
  fallback: `return target.emit(state.first?.head, state.table?.[key]?.selected?.code || '0', key);`,
  nullish: `return target.emit(state.first?.head, state.table?.[key]?.selected?.code ?? '0', key);`,
  repeated: `
    target.emit(state.first?.head, state.table?.[key]?.selected?.code || '0', key);
    return target.emit(state.last?.label, state.table?.[key]?.selected?.id || '1');`,
  nestedCall: `return target.emit(state.first?.head, select(state.table?.[key]?.selected?.code || '0'), key);`,
  stagedField: `return target.emit({handler: () => state}, {
    leading: select('leading'), nested: {value: state.index.get(state.lookupKey || key)?.mark || select('fallback')}
  });`,
  stagedNullish: `return target.emit({handler: () => state}, {
    leading: select('leading'), value: state.index.get(state.lookupKey ?? key)?.mark ?? select('fallback')
  });`,
  stagedObserved: `
    const selected = state.index.get(state.lookupKey || key);
    select(selected);
    return target.emit({handler: () => state}, {
      leading: select('leading'), nested: {value: selected?.mark || select('fallback')}
    });`,
  stagedArms: `return target.emit(key, {entry: state.dark
    ? state.index.get(state.lookupKey || key)?.dark
    : state.index.get(state.lookupKey || key)?.light});`,
  stagedArmsOutsideKey: `
    const selectedKey = state.lookupKey || key;
    return target.emit(key, {entry: state.dark
      ? state.index.get(selectedKey)?.dark
      : state.index.get(selectedKey)?.light});`,
  predicatePrefix: `return target.emit(
    state.enabled ? (state.index.get(state.lookupKey || key) || new state.Default()) : new state.Default(),
    state.side ? 'left' : 'right', key);`,
  predicatePrefixObserved: `
    const lookupKey = state.lookupKey || key;
    select(lookupKey);
    return target.emit(
      state.enabled ? (state.index.get(lookupKey) || new state.Default()) : new state.Default(),
      state.side ? 'left' : 'right', lookupKey);`,
  computedOptionalFallback: `return target.emit(
    state.table?.entry?.selected?.[state.lookupKey || key] || 'fallback', key);`,
  computedOptionalNullish: `return target.emit(
    state.table?.entry?.selected?.[state.lookupKey || key] ?? select('fallback'), key);`,
  computedOptionalOutsideKey: `
    const selectedKey = state.lookupKey || key;
    return target.emit(state.table?.entry?.selected?.[selectedKey] || 'fallback', key);`,
  retainedArm: `
    let answer;
    if (state.enabled) {
      let image = state.image;
      if (image.indexOf('images/') !== -1) image = image.split('/')[1];
      answer = state.prefix + image;
    } else answer = state.last.label;
    return answer;`,
  sharedJoinField: `return target.emit({leading: select('leading'), visible:
    state.active && (state.first?.head === state.lookupKey || ${selectedCode} == state.lookupKey)});`,
  sharedJoinModule: `return target.emit(key, {leading: select('leading'), visible:
    state.active && (state.first?.head === modes.kind || ${selectedCode} === modes.code)},
    undefined, undefined, undefined, ${chained});`,
  sharedJoinComputed: `return target.emit({visible: state.active ||
    (state.first?.head === state.lookupKey && state.table?.[key]?.selected?.code !== state.lookupKey)});`,
  sharedJoinCall: `
    if (!(state.enabled || (state.side && state.active))) return select('skip');
    if (target.emit(state.first?.head ?? select('fallback'), state.lookupKey, key,
        {handler: () => state})) return select('accepted');
    return select('declined');`,
  sharedJoinCallSeparateRead: `
    if (!(state.enabled || (state.side && state.active))) return select('skip');
    const argument = state.first?.head ?? select('fallback');
    if (target.emit(argument, state.lookupKey, key, {handler: () => state})) return select('accepted');
    return select('declined');`,
  phasedPrefix: `
    try {
      return target.emit('prefix:' + select('left') + state.table?.[key]?.selected?.code);
    } catch (error) { return recover(error); }`,
  phasedSuffix: `
    try {
      return target.emit(state.table?.[key]?.selected?.code + select('suffix'));
    } catch (error) { return recover(error); }`,
  phasedAfterJoin: `
    try { select('before'); } catch (error) { recover(error); }
    return target.emit('prefix:' + state.table?.[key]?.selected?.code + select('suffix'));`,
};

function observe(send, shape, code, fault) {
  const events = [];
  const failure = new Error('sentinel');
  function at(name, value) {
    events.push(name);
    if (name === fault) throw failure;
    return value;
  }
  const key = {[Symbol.toPrimitive]() { return at('key', 'entry'); }};
  const selected = {get code() {
    if (fault === 'replace chain') Object.defineProperty(receivers[1], 'add', {value: () => at('replacement add')});
    return at('code', code);
  }, get id() { return at('id', code); },
  get entry() { return at('computed entry', code); },
  get present() { return at('computed present', code); }};
  const row = {get selected() { return at('selected', shape === 'no selected' ? null : selected); }};
  const table = {get entry() { return at('entry', shape === 'no row' ? null : row); }};
  const first = {get head() { return at('head', 'head'); }};
  const index = {get get() {
    return at('lookup getter', function (value) {
      events.push(['lookup', this === index, value === key]);
      const result = shape === 'no row' ? null : shape === 'no selected' ? code : {
        get mark() { return at('mark', code); },
        get dark() { return at('dark result', code); },
        get light() { return at('light result', code); },
      };
      return at('lookup call', result);
    });
  }};
  const image = {
    get indexOf() {
      return at('indexOf getter', function () {
        events.push(['indexOf receiver', this === image]);
        return at('indexOf', shape === 'no row' ? -1 : 0);
      });
    },
    get split() {
      return at('split getter', function () {
        events.push(['split receiver', this === image]);
        return at('split', {get 1() { return at('split item', code); }});
      });
    },
    [Symbol.toPrimitive]() { return at('image conversion', 'original'); },
  };
  const state = {
    get first() {
      if (fault === 'replace chain') Object.defineProperty(target, 'emit', {value: () => at('replacement emit')});
      return at('first', shape === 'no first' ? null : first);
    },
    get table() { return at('table', shape === 'no table' ? null : table); },
    get chainHead() {
      if (fault === 'replace member') Object.defineProperty(target, 'emit', {value: () => at('replacement emit')});
      return at('chain head', shape === 'no first' || shape === 'no table' ? null : receivers[0]);
    },
    get chainTail() { return at('chain tail', shape === 'no table' ? null : receivers[0]); },
    get methodKey() { return at('method key', 'add'); },
    get last() { return at('last', {get label() { return at('label', 'last'); }}); },
    get index() { return at('index', index); },
    get dark() { return at('dark', shape === 'all present' || shape === 'no table'); },
    get enabled() { return at('enabled', shape !== 'no first'); },
    get active() { return at('active', shape === 'no first' ? code : shape !== 'no table'); },
    get side() { return at('side', shape === 'all present'); },
    get image() { return at('image', image); },
    get prefix() { return at('prefix', 'assets:'); },
    get Default() {
      return at('default getter', function () { return at('construct', {generated: true}); });
    },
    get lookupKey() {
      if (fault === 'replace lookup') Object.defineProperty(index, 'get', {value: () => at('replacement lookup')});
      if (fault === 'replace member') Object.defineProperty(target, 'emit', {value: () => at('replacement emit')});
      return at('lookup key', shape === 'all present' ? 'present' : null);
    },
  };
  const describe = value => {
    if (value === key) return '<key>';
    if (typeof value?.handler === 'function') return ['handler', value.handler() === state];
    const receiver = receivers.indexOf(value);
    return receiver < 0 ? value : ['receiver', receiver];
  };
  const target = {get emit() {
    return at('emit', function (...args) {
      events.push(['invocation', this === target, ...args.map(describe)]);
      return at('call', args[1]);
    });
  }};
  const receivers = Array.from({length: 3}, (_, index) => ({
    get add() {
      return at(`add getter ${index}`, function (label, value, ...rest) {
        events.push(['add', index, this === receivers[index], label, describe(value), ...rest.map(describe)]);
        const next = label === 'guarded first' && shape === 'no selected' ? null : receivers[index + 1] ?? label;
        return at(`add call ${index}`, next);
      });
    },
    [Symbol.toPrimitive]() { return at('saved conversion', `receiver ${index}`); },
  }));
  const select = value => {
    if (fault === 'replace') Object.defineProperty(target, 'emit', {
      value: () => at('replacement'),
    });
    return at('select', [value]);
  };
  const recover = error => at('recover', ['caught', error.name, error === failure]);
  try {
    const value = send(target, state, key, select, recover, receivers[0]);
    events.push(['result', typeof value?.handler === 'function' ? [value.output, value.handler() === state] : describe(value)]);
  }
  catch (error) { events.push(['throw', error.name, error === failure]); }
  return events;
}

async function checkObjectMemberReference() {
  const accessor = '{get read() {return env.key;}, tilt: -point}';
  const tone = 'tone: env.predicate ? env.wide : env.narrow';
  const variants = {
    nestedAccessor: `return receiver.emit({child: ${accessor}, ${tone}});`,
    ownerAccessor: `return receiver.emit({get read() {return env.key;}, ${tone}});`,
    accessorLoop: `for (let i = 0; i < 2; i++) {receiver.emit({child: ${accessor}, ${tone}});}`,
    accessorPair: `return receiver.emit({child: {get read() {return env.key;}, set read(value) {env.write(value);}}, ${tone}});`,
    ordinaryMethod: `return receiver.emit({child: {read() {return env.key;}}, ${tone}});`,
    observedAccessor: `const child = ${accessor}; env.expose(child); return receiver.emit({child, ${tone}});`,
    observedInsideArgument: `return receiver.emit({child: env.remember({get read() {return env.key;}}), ${tone}});`,
  };
  const observe = (run, choose, replace, fault) => {
    const events = [];
    const sentinel = {};
    const at = (event, value) => {
      events.push(event);
      if (event === fault) throw sentinel;
      return value;
    };
    let exposed;
    const receiver = {get emit() { return at('read emit', function (item) {
      assert.equal(this, receiver);
      at('call emit');
      const home = item.child ?? item;
      if (exposed) assert.equal(home, exposed);
      const descriptor = Object.getOwnPropertyDescriptor(home, 'read');
      const result = descriptor.get ? descriptor.get.call(home) : descriptor.value.call(home);
      if (descriptor.set) descriptor.set.call(home, item.tone);
      return [result, item.tone, home.tilt, Object.keys(home), descriptor.enumerable, descriptor.configurable];
    }); }};
    const env = {
      get predicate() {
        if (replace) Object.defineProperty(receiver, 'emit', {value() { return at('replacement'); }});
        return at('predicate', choose);
      },
      get wide() { return at('wide', 3); },
      get narrow() { return at('narrow', 5); },
      get key() { return at('key', 7); },
      write(value) { events.push(['setter value', value]); return at('setter'); },
      expose(value) { exposed = value; return at('expose'); },
      remember(value) { exposed = value; return at('observe prefix', value); },
    };
    const point = {[Symbol.toPrimitive]() { return at('point', 11); }};
    try {
      return {events, result: run(receiver, env, point)};
    } catch (error) {
      assert.equal(error, sentinel);
      return {events, threw: true};
    }
  };
  let cases = 0;
  for (const [name, body] of Object.entries(variants)) {
    const source = `export function run(receiver, env, point) { ${body} }`;
    const input = join(root, name + '.js');
    writeFileSync(input, source);
    const expected = (await import('data:text/javascript,' + encodeURIComponent(source))).run;
    for (const optimization of [0, 1, 2]) {
      const out = join(root, `${name}-O${optimization}`);
      execFileSync(compiler, ['--module', '--merge-abc', '--target-api-version=18',
        `--opt-level=${optimization}`, `--output=${out}.abc`, input]);
      execFileSync(engine, [out + '.abc', out, '--debug-artifacts', '--workers', '8', '--value-source']);
      const {records} = JSON.parse(readFileSync(join(out, 'manifest.json'), 'utf8'));
      const record = records.find(item => item.source_status !== 2);
      assert.ok(record?.source_complete, `${out} ${JSON.stringify(record?.source_failure)}`);
      const emitted = readFileSync(join(out, record.source), 'utf8');
      const actual = (await import('data:text/javascript,' + encodeURIComponent(emitted))).run;
      for (const choose of [false, true]) for (const replace of [false, true])
        for (const fault of [null, 'read emit', 'predicate', 'wide', 'narrow', 'key', 'setter', 'expose', 'observe prefix', 'point', 'call emit']) {
          assert.deepEqual(observe(actual, choose, replace, fault), observe(expected, choose, replace, fault),
            `${out}/${choose}/${replace}/${fault}`);
          cases++;
        }
    }
  }
  return cases;
}

async function checkPublishedSiblingOperands() {
  const operands = ['theme.clock?.color', 'theme.clock.style?.mode',
    'theme.clock.style?.main', 'theme.clock.style?.alpha'];
  function observe(run, hasManager, shape, fault) {
    const events = [];
    const sentinel = {};
    const at = (event, value) => {
      events.push(event);
      if (event === fault) throw sentinel;
      return value;
    };
    const style = {
      get mode() { return at('mode', 2); },
      get main() { return at('main', 3); },
      get alpha() { return at('alpha', 4); },
    };
    const manager = {get emit() {
      return at('emit read', function (...args) {
        assert.equal(this, manager);
        events.push(args);
        return at('emit call');
      });
    }};
    const clock = {
      get color() {
        if (fault === 'replace emit') Object.defineProperty(manager, 'emit', {
          value: () => at('replacement emit'),
        });
        return at('color', 1);
      },
      get family() { return at('family', 'clock'); },
      get style() { return at('style', shape === 'no style' ? null : style); },
    };
    const theme = shape === 'no theme' ? null : {
      get clock() { return at('clock', shape === 'no clock' ? null : clock); },
    };
    const output = {get finish() {
      return at('finish read', function (...args) {
        assert.equal(this, output);
        return at('finish call', args);
      });
    }};
    try {
      return {events, value: run(hasManager ? manager : null, theme, output)};
    } catch (error) {
      assert.equal(error, sentinel);
      return {events, threw: true};
    }
  }
  let cases = 0;
  for (const count of [2, 3, 4]) for (const remember of [false, true]) {
    const args = operands.slice(0, count);
    const prefix = remember ? `const first = ${args.shift()}; output.finish(first);` : '';
    if (remember) args.unshift('first');
    const source = `export function run(manager, theme, output) {
      let marker = [];
      if (manager && theme?.clock) {
        ${prefix}
        manager.emit(${args.join(', ')});
        marker = [1];
      }
      return output.finish((theme?.clock)?.family, marker);
    }`;
    const expected = (await import('data:text/javascript,' + encodeURIComponent(source))).run;
    const label = `published-siblings-${count}-${remember}`;
    const input = join(root, label + '.js');
    writeFileSync(input, source);
    for (const optimization of [0, 1, 2]) {
      const out = join(root, `${label}-O${optimization}`);
      execFileSync(compiler, ['--module', '--merge-abc', '--target-api-version=18',
        `--opt-level=${optimization}`, `--output=${out}.abc`, input]);
      execFileSync(engine, [out + '.abc', out, '--debug-artifacts', '--workers', '8', '--value-source']);
      const {records} = JSON.parse(readFileSync(join(out, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      assert.ok(record?.source_complete, `${out} ${JSON.stringify(record?.source_failure)}`);
      const {run} = await import(pathToFileURL(join(out, record.source)));
      for (const hasManager of [false, true]) for (const shape of ['present', 'no theme', 'no clock', 'no style'])
        for (const fault of [null, 'clock', 'style', 'color', 'mode', 'main', 'alpha', 'family',
          'emit read', 'emit call', 'finish read', 'finish call', 'replace emit']) {
          assert.deepEqual(observe(run, hasManager, shape, fault), observe(expected, hasManager, shape, fault),
            `${out}/${hasManager}/${shape}/${fault}`);
          ++cases;
        }
    }
  }
  return cases;
}

async function checkSiblingOperands() {
  const sources = {
    siblingCalls: 'return target.emit(state.skip ? "skip" : state.left?.get() == state.right?.get() ? "same" : "different");',
    siblingComputed: 'return target.emit(state.skip ? "skip" : state.left?.[state.key] < state.right?.get() ? "less" : "other");',
    siblingConditional: 'return target.emit(state.skip ? "skip" : state.left?.get() === (state.test ? state.one : state.two) ? "same" : "different");',
    siblingThree: 'return target.emit(state.skip ? "skip" : select(state.left?.get(), state.middle?.get(), state.right?.get()) ? "yes" : "no");',
    siblingFour: 'return target.emit(state.skip ? "skip" : select(state.left?.get(), state.middle?.get(), state.right?.get(), state.last?.get()) ? "yes" : "no");',
    siblingDecisionArms: `return target.emit(state.skip
      ? (state.left?.get() < state.middle?.get() || state.test ? "short" : "long")
      : (state.left?.get() === state.right?.get() && state.one));`,
    retainedSiblingDecision: `const saved = state.right?.get();
      return target.emit(state.skip ? saved : state.left?.get() === state.middle?.get() ? saved : state.two);`,
    retainedObservation: 'const left = state.left?.get(); select(left); return target.emit(state.skip ? left : left == state.right?.get() ? 1 : 2);',
    literalReference: `return target.emit({leading: state.last?.get(),
      nested: state.inner.get(state.middle?.get()),
      text: 'prefix:' + state.left?.get() + ';' + state.right?.get() + '.'});`,
    literalReferenceComputed: `return target.emit({leading: state.last?.get(),
      nested: state.inner.get(state.middle?.get()),
      text: 'prefix:' + state.left?.[state.key] + ';' + state.right?.get() + '.'});`,
    literalReferenceRetained: `const value = state.middle?.get(); select(value);
      return target.emit({nested: state.inner.get(value),
      text: 'prefix:' + state.left?.get() + ';' + state.right?.get() + '.'});`,
  };
  const observeSiblings = (run, skip, mask, rightValue, fault) => {
    const events = [];
    const exception = {};
    const at = (event, value) => {
      events.push(event);
      if (event === fault) throw exception;
      return value;
    };
    const target = { get emit() {
      return at('read emit', function (value) {
        assert.equal(this, target);
        return at('emit', value);
      });
    }};
    const leftValue = { [Symbol.toPrimitive]() { return at('convert left', 2); } };
    const key = { [Symbol.toPrimitive]() { return at('convert key', 'key'); } };
    const inner = {get get() {
      return at('read inner', function (value) {
        assert.equal(this, inner);
        return at('call inner', value);
      });
    }};
    const inputs = ['left', 'middle', 'right', 'last'].map((name, index) => {
      const object = { get get() {
        return at('read ' + name, function () {
          assert.equal(this, object);
          return at('call ' + name, index === 0 ? leftValue : index === 2 ? rightValue : index);
        });
      }, get key() { return at('computed read', leftValue); } };
      return mask & (1 << index) ? object : null;
    });
    const state = {
      get skip() { return at('skip', skip); },
      get left() { return at('left', inputs[0]); },
      get middle() {
        if (fault === 'replace inner')
          Object.defineProperty(inner, 'get', {value: () => at('replacement inner')});
        return at('middle', inputs[1]);
      },
      get inner() { return at('inner', inner); },
      get right() {
        if (fault === 'replace emit')
          Object.defineProperty(target, 'emit', {value: () => at('replacement')});
        return at('right', inputs[2]);
      },
      get last() { return at('last', inputs[3]); },
      get key() { return at('key', key); },
      get test() { return at('test', Boolean(mask & 1)); },
      get one() { return at('one', leftValue); },
      get two() { return at('two', undefined); },
    };
    const select = (...values) => {
      events.push(values.map(value => value === leftValue ? '<left>' : value));
      return at('select', values.every(value => value !== undefined));
    };
    try {
      const result = run(target, state, select);
      return { events, result: result === leftValue ? '<left>' : result };
    } catch (error) {
      assert.equal(error, exception);
      return { events, threw: true };
    }
  };
  let cases = 0;
  for (const [name, body] of Object.entries(sources)) {
    const text = `export function send(target, state, select) { ${body} }`;
    const expected = (await import('data:text/javascript,' + encodeURIComponent(text))).send;
    const input = join(root, name + '.js');
    writeFileSync(input, text);
    for (const optimization of [0, 1, 2]) {
      const out = join(root, `${name}-O${optimization}`);
      execFileSync(compiler, ['--module', '--merge-abc', '--target-api-version=18',
        `--opt-level=${optimization}`, `--output=${out}.abc`, input]);
      execFileSync(engine, [out + '.abc', out, '--debug-artifacts', '--workers', '8', '--value-source']);
      const { records } = JSON.parse(readFileSync(join(out, 'manifest.json'), 'utf8'));
      const record = records.find(item => item.source_status !== 2);
      assert.ok(record?.source_complete, `${name}-O${optimization} ${JSON.stringify(record?.source_failure)}`);
      const actual = (await import(pathToFileURL(join(out, record.source)))).send;
      for (const skip of [false, true]) for (const mask of [0, 1, 5, 11, 15])
        for (const right of [2, 3])
          for (const fault of [null, 'read emit', 'skip', 'left', 'read left', 'call left', 'middle',
            'call middle', 'right', 'call right', 'last', 'call last', 'key', 'convert key',
            'computed read', 'convert left', 'test', 'one', 'two', 'select', 'emit', 'replace emit',
            ...(name.startsWith('literalReference') ? ['inner', 'read inner', 'call inner', 'replace inner'] : [])]) {
            assert.deepEqual(observeSiblings(actual, skip, mask, right, fault),
              observeSiblings(expected, skip, mask, right, fault),
              `${name}/O${optimization}/${skip}/${mask}/${right}/${fault}`);
            ++cases;
          }
    }
  }
  return cases;
}

async function checkPhasedGuardedArguments() {
  const observe = async (run, subjectKind, code, fault, replace) => {
    const events = [];
    const failure = new Error('sentinel');
    const at = (name, value) => {
      events.push(name);
      if (name === fault) throw failure;
      return value;
    };
    const target = {get emit() {
      return at('emit getter', function (...args) {
        assert.equal(this, target);
        return at('emit', args.map(value => value === key ? 'key' : value));
      });
    }};
    const object = {
      get child() { return at('child', subjectKind === 'no child' ? null : object); },
      get pick() {
        if (replace) Object.defineProperty(target, 'emit', {value: () => at('replacement')});
        return at('pick getter', subjectKind === 'no method' ? undefined :
          subjectKind === 'not callable' ? 5 : function () {
            assert.equal(this, object);
            return at('pick', 'picked');
          });
      },
    };
    const key = {[Symbol.toPrimitive]() { return at('key conversion', 'pick'); }};
    const load = async () => at('load', {
      get first() { return at('first', 1); },
      get second() { return at('second', 2); },
      get keep() { return at('keep', code === undefined ? null : {get code() { return at('code', code); }}); },
    });
    try {
      const value = await run(target, subjectKind === 'no subject' ? null : object, load, key);
      events.push(['return', value instanceof Error ? [value.name, value === failure] : value]);
    } catch (error) {
      events.push(['throw', error.name, error === failure]);
    }
    return events;
  };
  let cases = 0;
  for (const optimization of [1, 2]) for (const {name, pick, tail, protect} of [
    {name: 'optional-named', pick: 'subject?.pick?.()', tail: 'result.keep?.code || 86400'},
    {name: 'optional-computed', pick: 'subject?.[extra]?.()', tail: 'result.keep?.code || 86400', protect: true},
    {name: 'optional-nullish', pick: 'subject?.pick?.()', tail: 'result.keep?.code ?? 86400', protect: true},
    {name: 'optional-nested-prefix', pick: 'subject?.child?.pick?.()', tail: 'result.keep?.code || 86400', protect: true},
    {name: 'optional-single-selection', pick: 'subject?.pick?.()', protect: true},
    {name: 'preserved-early-observation', pick: 'previous', tail: 'result.keep?.code || 86400', protect: true},
  ]) {
    const invoke = `return target.emit(${pick}, extra, result.first, result.second${tail ? ', ' + tail : ''});`;
    const source = `export async function run(target, subject, load, extra) {
      const result = await load();
      ${pick === 'previous' ? 'const previous = subject?.pick?.();' : ''}
      ${protect ? `try { ${invoke} } catch (e) { return e; }` : invoke}
    }`;
    const original = join(root, `${name}.mjs`);
    const input = join(root, `${name}.js`);
    const abc = join(root, `${name}.abc`);
    const output = join(root, name + '-O' + optimization);
    writeFileSync(original, source);
    writeFileSync(input, source);
    execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=18',
      `--opt-level=${optimization}`, `--output=${abc}`, input]);
    execFileSync(engine, [abc, output, '--debug-artifacts', '--workers', '8']);
    const record = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8')).records.find(item => item.source_status !== 2);
    assert.ok(record?.source_complete, `${name} ${JSON.stringify(record?.source_failure)}`);
    const expected = (await import(pathToFileURL(original))).run;
    const actual = (await import(pathToFileURL(join(output, record.source)))).run;
    for (const subject of ['present', 'no subject', 'no child', 'no method', 'not callable']) {
      for (const code of [undefined, null, false, 0, 'present']) {
        for (const fault of [undefined, 'load', 'emit getter', 'key conversion', 'child', 'pick getter',
          'pick', 'first', 'second', 'keep', 'code', 'emit']) {
          for (const replace of [false, true]) {
            assert.deepEqual(await observe(actual, subject, code, fault, replace),
              await observe(expected, subject, code, fault, replace), `${name}/${subject}/${code}/${fault}/${replace}`);
            cases++;
          }
        }
      }
    }
  }
  return cases;
}

async function checkLateGuardedRead() {
  const fixtures = [
    ['nullish', 'input.value ?? ""', 'outer.wrap(CALL)'],
    ['boolean', 'input.value || ""', 'outer.wrap(CALL)'],
    ['ternary', 'input.flag ? input.value : ""', 'finish(CALL)'],
    ['optional', 'input.value?.code ?? ""', 'finish(CALL)'],
  ];
  const observe = (create, mode, early, replace, fault) => {
    const events = [];
    const marker = new Error('injected effect');
    const event = (label, result) => {
      events.push(label);
      if (fault === label) throw marker;
      return result;
    };
    const payload = {get code() { return event('code', 22); }};
    const describe = args => args.map(value => value === payload ? 'input object' : value);
    const sink = {get send() {
      return event('lookup', function (...args) {
        assert.equal(this, sink);
        return event('send', describe(args));
      });
    }};
    const input = {
      get flag() { return event('flag', mode !== 'skipped'); },
      get value() {
        if (replace) Object.defineProperty(sink, 'send', {configurable: true, value(...args) {
          assert.equal(this, sink);
          return event('replacement', describe(args));
        }});
        return event('input', mode === 'empty' ? null : payload);
      },
    };
    const outer = {
      get wrap() {
        return event('outer lookup', function (value) {
          assert.equal(this, outer);
          return event('wrap', ['wrapped', value]);
        });
      },
      failed(error, saved) {
        const name = error === marker ? 'injected' : error.name;
        assert.ok(name === 'injected' || name === 'ReferenceError', name);
        events.push(['caught', name, saved]);
        return name;
      },
    };
    const style = {get kind() { return event('kind', 'selected style'); }};
    const palette = {get style() { return event('style', style); }};
    let beforeInitialization;
    const run = create(sink, callback => {
      if (early) beforeInitialization = callback(input);
      return palette;
    }, outer, value => event('finish', ['finished', value]));
    return {events, beforeInitialization, result: run(input)};
  };
  let count = 0;
  for (const [name, left, wrapper] of fixtures) {
    const expression = wrapper.replace('CALL', `sink.send(${left}, palette.style.kind)`);
    const text = `export function create(sink, before, outer, finish) {
      function run(input) {
        let saved;
        try { saved = ${expression}; return saved; }
        catch (error) { return outer.failed(error, saved); }
      }
      const palette = before(run);
      return run;
    }`;
    const original = await import('data:text/javascript,' + encodeURIComponent(text));
    for (const api of [18, 24]) for (const opt of [0, 1, 2]) {
      const stem = `late-read-${name}-api${api}-O${opt}`;
      const input = join(root, stem + '.js'), abc = join(root, stem + '.abc'), output = join(root, stem);
      writeFileSync(input, text);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js',
        `--target-api-version=${api}`, `--opt-level=${opt}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--debug-artifacts', '--workers', '8']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      assert.ok(record?.source_complete, `${stem} ${JSON.stringify(record?.source_failure)}`);
      const restored = await import('data:text/javascript,' +
        encodeURIComponent(readFileSync(join(output, record.source), 'utf8')));
      for (const mode of ['empty', 'present', 'skipped']) {
        for (const early of [true, false]) for (const replace of [true, false]) {
          for (const fault of [null, 'outer lookup', 'lookup', 'flag', 'input', 'code', 'style', 'kind', 'send',
            'replacement', 'wrap', 'finish']) {
            assert.deepEqual(observe(restored.create, mode, early, replace, fault),
              observe(original.create, mode, early, replace, fault), `${stem} ${mode} ${early} ${replace} ${fault}`);
            ++count;
          }
        }
      }
    }
  }
  return count;
}

async function checkSpreadOperands() {
  const inputs = [
    'result.extra?.options',
    'result.extra?.options || {}',
    'result.extra?.options ?? {}',
  ];
  let cases = 0;
  const symbol = Symbol('spread');
  const faults = [null, 'lookup', 'data', 'mode', 'extra', 'options',
    'ownKeys', 'descriptor', 'spread value', 'call'];
  for (const [index, expression] of inputs.entries()) {
    const source = `export function run(client, result) {
      return client.build({mode: result.data.mode, ...(${expression})});
    }`;
    const expected = (await import(`data:text/javascript,${encodeURIComponent(source)}`)).run;
    const input = join(root, `spread-operand-${index}.js`);
    writeFileSync(input, source);
    for (const api of [12, 18, 24]) for (const opt of [0, 1, 2]) {
      const name = `spread-operand-${index}-api${api}-O${opt}`;
      const output = join(root, name);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', `--target-api-version=${api}`,
        `--opt-level=${opt}`, `--output=${output}.abc`, input]);
      execFileSync(engine, [output + '.abc', output, '--debug-artifacts', '--workers', '8']);
      const record = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8')).records
        .find(item => item.source_status !== 2);
      assert.ok(record?.source_complete, `${name} ${JSON.stringify(record?.source_failure)}`);
      const actual = (await import(pathToFileURL(join(output, record.source)))).run;
      const failure = {};
      function observe(run, spreadSource, fault) {
        const events = [];
        const event = name => {
          events.push(name);
          if (name === fault) throw failure;
        };
        const client = {
          get build() {
            event('lookup');
            return function (config) {
              assert.equal(this, client);
              event('call');
              assert.equal(Object.getPrototypeOf(config), Object.prototype);
              return Object.getOwnPropertyDescriptors(config);
            };
          },
        };
        const from = Object.create(null, {
          mode: {get() { event('spread value'); return 'overridden'; }, enumerable: true},
          ['__proto__']: {value: 'own key', enumerable: true},
          hidden: {value: 'unread'},
          [symbol]: {value: 'symbol key', enumerable: true},
        });
        const proxy = new Proxy(from, {
          ownKeys(target) { event('ownKeys'); return Reflect.ownKeys(target); },
          getOwnPropertyDescriptor(target, key) {
            event('descriptor');
            return Reflect.getOwnPropertyDescriptor(target, key);
          },
        });
        const result = {
          get data() {
            event('data');
            Object.defineProperty(client, 'build', {value() { assert.fail('member looked up again'); }});
            return {get mode() { event('mode'); return 'initial'; }};
          },
          get extra() {
            event('extra');
            return spreadSource === 'absent' ? null : {
              get options() { event('options'); return spreadSource === 'proxy' ? proxy : spreadSource; },
            };
          },
        };
        try { return [run(client, result), events]; }
        catch (error) { assert.equal(error, failure); return [error, events]; }
      }
      for (const value of ['absent', null, false, 0, 'text', 'proxy']) for (const fault of faults) {
        assert.deepEqual(observe(actual, value, fault), observe(expected, value, fault), `${name}/${value}/${fault}`);
        cases++;
      }
    }
  }
  return cases;
}

async function checkNestedFallbackOperands() {
  const observe = async ({run, reporter, masking}, field, hasInput, fault, replace) => {
    const events = [];
    const failure = new Error('sentinel');
    const at = (event, value) => {
      events.push(event);
      if (event === fault) throw failure;
      return value;
    };
    Object.defineProperty(reporter, 'report', {configurable: true, get() {
      return at('report getter', function (...args) {
        assert.equal(this, reporter);
        return at('report', args);
      });
    }});
    Object.defineProperty(masking, 'hide', {configurable: true, get() {
      if (replace) Object.defineProperty(reporter, 'report',
        {value: () => at('replacement'), configurable: true});
      return at('hide getter', function (value) {
        assert.equal(this, masking);
        return at('hide', {[Symbol.toPrimitive]() { return at('conversion', value); }});
      });
    }});
    const state = {
      get event() { return at('event', 10); },
      get panel() { return at('panel', 20); },
      get payload() { return at('payload', 30); },
      fail(error) { return at('catch', error); },
    };
    const request = () => at('request', field === 'absent' ? null :
      {get description() { return at('description', field); }});
    const input = hasInput ? {get code() { return at('code', 'checked'); }} : undefined;
    const result = await run(request, input, state);
    return [events, result === failure ? 'original exception' : result];
  };
  const load = async path => {
    const dependencies = ['fallback-reporter.mjs', 'fallback-masking.mjs'].map(name => join(dirname(path), name));
    for (const dep of dependencies) writeFileSync(dep, 'export default {};');
    const [reporter, masking] = await Promise.all(dependencies.map(dep => import(pathToFileURL(dep))));
    return {run: (await import(pathToFileURL(path))).run, reporter: reporter.default, masking: masking.default};
  };
  let count = 0;
  for (const optimization of [1, 2]) for (const asyncCall of [false, true]) {
    const name = asyncCall ? 'fallback-await' : 'fallback-sync';
    const input = join(root, name + '.js');
    const output = join(root, name + '-O' + optimization);
    writeFileSync(input, `
      import reporter from './fallback-reporter.mjs';
      import masking from './fallback-masking.mjs';
      export ${asyncCall ? 'async ' : ''}function run(request, input, state) {
        try {
          const result = ${asyncCall ? 'await ' : ''}request();
          return reporter.report(state.event, 'context', state.panel,
            result?.description ?? ('' + ('label ' + masking.hide(input?.code) + '')), state.payload);
        } catch (error) { return state.fail(error); }
      }`);
    execFileSync(compiler, ['--module', '--merge-abc', '--target-api-version=18',
      `--opt-level=${optimization}`, `--output=${output}.abc`, input]);
    execFileSync(engine, [output + '.abc', output, '--debug-artifacts', '--workers', '8']);
    const record = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8')).records
      .find(item => item.source_status !== 2);
    assert.ok(record?.source_complete, `${name} ${JSON.stringify(record?.source_failure)}`);
    const expected = await load(input);
    const actual = await load(join(output, record.source));
    for (const field of ['absent', undefined, null, '', 'kept']) for (const hasInput of [false, true])
      for (const replace of [false, true]) for (const fault of [null, 'request', 'report getter', 'event', 'panel',
        'description', 'hide getter', 'code', 'hide', 'conversion', 'payload', 'report']) {
        assert.deepEqual(await observe(actual, field, hasInput, fault, replace),
          await observe(expected, field, hasInput, fault, replace), `${name}/${field}/${hasInput}/${fault}/${replace}`);
        count++;
      }
  }
  return count;
}

async function checkComposedEarlierArguments() {
  const short = '"x" + data?.a + ":" + data?.b';
  const call = (text, tail = 'data?.nested?.get()') =>
    `return target.emit("tag", ${text}, undefined, ${tail}, state.end());`;
  const variants = {
    caught: `try { ${call(short)} } catch (error) { return error; }`,
    suspended: `try { await mutate(); ${call(`${short} + ":" + data?.c`)} } catch (error) { return error; }`,
    afterCatch: `try { mutate(); } catch (error) { recover(error); } ${call(`${short} + mutate()`)}`,
    retained: `const text = ${short}; try { ${call('text')} } catch (error) { return error; }`,
  };
  const observe = async (run, shape, fault) => {
    const events = [];
    const failure = new Error('sentinel');
    const at = (event, value) => {
      events.push(event);
      if (event === fault) throw failure;
      return value;
    };
    const target = {get emit() {
      return at('read emit', function (...values) {
        assert.equal(this, target);
        return at('emit', values);
      });
    }};
    const value = name => ({[Symbol.toPrimitive]() { return at('convert ' + name, name); }});
    const inner = {get get() {
      return at('read inner', function () {
        assert.equal(this, inner);
        return at('inner', 'value');
      });
    }};
    const data = {
      get a() {
        if (fault === 'replace emit')
          Object.defineProperty(target, 'emit', {value: () => at('replacement', ['new'])});
        return at('read a', value('a'));
      },
      get b() { return at('read b', value('b')); },
      get c() { return at('read c', value('c')); },
      get nested() { return at('nested', shape === 'no inner' ? null : inner); },
    };
    const state = {get end() {
      return at('read end', function () { assert.equal(this, state); return at('end', -1); });
    }};
    try {
      const result = await run(target, shape === 'no data' ? null : data, state,
        () => at('mutate', 'after'), error => { assert.equal(error, failure); at('recover'); });
      return [events, result === failure ? 'caught' : result];
    } catch (error) {
      assert.equal(error, failure);
      return [events, 'escaped'];
    }
  };
  let count = 0;
  for (const [name, body] of Object.entries(variants)) {
    const source = `export ${name === 'suspended' ? 'async ' : ''}function run(target, data, state, mutate, recover) { ${body} }`;
    const expected = (await import('data:text/javascript,' + encodeURIComponent(source))).run;
    const input = join(root, `composed-argument-${name}.js`);
    writeFileSync(input, source);
    for (const optimization of [0, 1, 2]) {
      const out = join(root, `composed-argument-${name}-O${optimization}`);
      execFileSync(compiler, ['--module', '--merge-abc', '--target-api-version=18',
        `--opt-level=${optimization}`, `--output=${out}.abc`, input]);
      execFileSync(engine, [out + '.abc', out, '--debug-artifacts', '--workers', '8', '--value-source']);
      const records = JSON.parse(readFileSync(join(out, 'manifest.json'), 'utf8')).records;
      const record = records.find(item => item.source_status !== 2);
      assert.ok(record?.source_complete, `${name}/O${optimization} ${JSON.stringify(record?.source_failure)}`);
      const actual = (await import(pathToFileURL(join(out, record.source)))).run;
      for (const state of ['all present', 'no data', 'no inner'])
        for (const fault of [null, 'read emit', 'read a', 'convert a', 'read b', 'convert b', 'read c', 'convert c',
          'nested', 'read inner', 'inner', 'read end', 'end', 'emit', 'mutate', 'replace emit']) {
          assert.deepEqual(await observe(actual, state, fault), await observe(expected, state, fault),
            `${name}/O${optimization}/${state}/${fault}`);
          ++count;
        }
    }
  }
  return count;
}

async function checkEarlierSelections() {
  const variants = {
    ifElse: `
      if (!sizes.empty(big)) initial = 'file://' + big;
      else if (!sizes.empty(mid)) { this.log('middle'); initial = 'file://' + mid; }`,
    shortCircuit: `
      if (!sizes.empty(big)) initial = 'file://' + big;
      else if (!sizes.empty(mid) && this.report()) {
        this.log('middle'); initial = 'file://' + mid;
      }`,
    singleIf: `if (!sizes.empty(big)) initial = 'file://' + big;`,
  };
  const load = async file => {
    const imports = ['prefix-sizes.mjs', 'prefix-cache.mjs'].map(name => join(dirname(file), name));
    for (const path of imports) writeFileSync(path, 'export default {};');
    const [sizes, cache] = await Promise.all(imports.map(path => import(pathToFileURL(path))));
    return {Service: (await import(pathToFileURL(file))).Service, sizes: sizes.default, cache: cache.default};
  };
  const observe = ({Service, sizes, cache}, big, mid, nick, fault) => {
    const events = [];
    const exception = {};
    const at = (name, value) => {
      events.push(name);
      if (fault === name) throw exception;
      return value;
    };
    const service = new Service();
    const target = {get emit() {
      return at('get emit', function (item) {
        assert.equal(this, target);
        at('emit');
        events.push(item);
      });
    }};
    Object.assign(sizes, {
      image(size) { return at(size, size === 'large' ? big : mid); },
      empty(value) { return at('empty ' + value, value === ''); },
    });
    Object.assign(cache, {
      core() { return at('core', {id: 27}); },
      info() {
        return {
          get pic() { return at('pic', {url: 'photo'}); },
          get nick() {
            Object.defineProperty(target, 'emit', {value() { return at('replacement'); }});
            return at('nick', nick);
          },
        };
      },
    });
    Object.assign(service, {
      log() { return at('log'); },
      report() { return at('report', nick !== ''); },
      fallback() { return at('fallback', 'default'); },
    });
    Object.defineProperty(service, 'target', {get() { return at('target', target); }});
    try {
      service.init('original');
      return {events};
    } catch (error) {
      assert.equal(error, exception);
      return {events, threw: true};
    }
  };
  let cases = 0;
  for (const [name, body] of Object.entries(variants)) {
    const input = join(root, `earlier-selection-${name}.js`);
    writeFileSync(input, `
      import sizes from './prefix-sizes.mjs';
      import cache from './prefix-cache.mjs';
      export class Service {
        init(initial) {
          const big = sizes.image('large'), mid = sizes.image('middle');
          ${body}
          this.target.emit({id: cache.core().id, path: initial, url: cache.info().pic.url,
            nick: cache.info().nick ?? this.fallback(), done: false});
        }
      }`);
    const expected = await load(input);
    for (const level of [0, 1, 2]) {
      const out = join(root, `earlier-selection-${name}-O${level}`);
      execFileSync(compiler, ['--module', '--merge-abc', '--target-api-version=18',
        `--opt-level=${level}`, `--output=${out}.abc`, input]);
      execFileSync(engine, [out + '.abc', out, '--debug-artifacts', '--workers', '8']);
      const {records} = JSON.parse(readFileSync(join(out, 'manifest.json'), 'utf8'));
      const record = records.find(item => item.source_status !== 2);
      assert.ok(record?.source_complete, `${name}/O${level} ${JSON.stringify(record?.source_failure)}`);
      const actual = await load(join(out, record.source));
      for (const big of ['', 'large.jpg']) for (const mid of ['', 'middle.jpg'])
        for (const nick of [null, undefined, '', 'saved'])
          for (const fault of [null, 'large', 'empty ', 'report', 'log', 'target', 'get emit',
            'core', 'pic', 'nick', 'fallback', 'emit']) {
            assert.deepEqual(observe(actual, big, mid, nick, fault), observe(expected, big, mid, nick, fault),
              `${name}/O${level}/${big}/${mid}/${nick}/${fault}`);
            cases++;
          }
    }
  }
  return cases;
}

async function checkCompletedSelectionSnapshots() {
  const choice = 'source.list[key].section?.[source.offset - (key === 0 ? 0 : source.count[key - 1]) - 1]?.times ?? 0';
  const reference = `source.player?.seekTo((${choice}) * 1000)`;
  const programs = {
    returned: `return ${reference};`,
    discarded: `${reference};`,
    selectedValue: `return source.player?.seekTo(${choice});`,
    earlierSelection: `source.remember(source.previous?.value ?? 1); return ${reference};`,
    looped: `for (let i = 0; i < source.limit; i++) { if (i === key) return ${reference}; }`,
  };
  function observe(run, key, absent, fault) {
    const trace = [];
    const marker = {};
    const at = (name, value) => {
      trace.push(name);
      if (name === fault) throw marker;
      return value;
    };
    const player = {get seekTo() {
      return at('callee', function (value) {
        assert.equal(this, player);
        return at('call', value);
      });
    }};
    const duration = {[Symbol.toPrimitive]() { return at('coerce', 2); }};
    const item = {get times() { return at('times', absent === 'times' ? null : duration); }};
    const section = {};
    const list = {};
    for (const index of [0, 1]) {
      Object.defineProperty(section, index, {get() { return at('lookup', absent === 'item' ? null : item); }});
      Object.defineProperty(list, index, {get() { return at('entry', {get section() {
        if (fault === 'replace') Object.defineProperty(player, 'seekTo', {value() { return at('replacement'); }});
        return at('section', absent === 'section' ? null : section);
      }}); }});
    }
    const source = {
      get player() { return at('receiver', absent === 'receiver' ? null : player); },
      get list() { return at('list', list); },
      get offset() { return at('offset', 2); },
      get count() { return at('count', {get 0() { return at('prior count', 1); }}); },
      get previous() { return at('previous', {get value() { return at('previous value', 3); }}); },
      remember(value) { assert.equal(this, source); assert.equal(value, 3); at('remember'); },
      get limit() { return at('limit', 2); },
    };
    try {
      const result = run(source, key);
      return {trace, result: result === duration ? '<value>' : result};
    } catch (error) {
      if (error !== marker) throw error;
      return {trace, raised: true};
    }
  }
  let comparisons = 0;
  for (const [name, body] of Object.entries(programs)) {
    const input = join(root, `completion-${name}.js`);
    const text = `export function run(source, key) { ${body} }`;
    writeFileSync(input, text);
    const expected = (await import(`data:text/javascript,${encodeURIComponent(text)}`)).run;
    for (const api of [12, 18]) for (const opt of [0, 1, 2]) {
      const label = `${name}-API${api}-O${opt}`;
      const output = join(root, `completion-${label}`);
      const bytecode = output + '.abc';
      const profile = api === 12 ? ['--target-api-sub-version=beta1'] : [];
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', `--target-api-version=${api}`,
        ...profile, `--opt-level=${opt}`, `--output=${bytecode}`, input]);
      execFileSync(engine, [bytecode, output, '--debug-artifacts', '--value-source', '--workers', '8']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      assert.ok(record?.source_complete, `${label} ${JSON.stringify(record?.source_failure)}`);
      const actual = (await import(pathToFileURL(join(output, record.source)))).run;
      for (const key of [0, 1]) for (const absent of [null, 'receiver', 'section', 'item', 'times']) {
        const baseline = observe(expected, key, absent, null);
        for (const fault of [null, 'replace', ...new Set(baseline.trace)]) {
          assert.deepEqual(observe(actual, key, absent, fault), observe(expected, key, absent, fault),
            `${label}, ${key}, ${absent}, ${fault}`);
          ++comparisons;
        }
      }
    }
  }
  return comparisons;
}

async function checkRestoredSnapshotPrefixes() {
  const programs = [
    ['snapshot-full', '', 'index === 0 && next === 1 ? 1 : index'],
    ['snapshot-no-late-selection', '', 'index'],
    ['snapshot-prior-effect', 'source.prepare();', 'index'],
  ];
  function observe(run, key, flag, second, failure) {
    const trace = [];
    const marker = {};
    const at = (name, value) => {
      trace.push(name);
      if (name === failure) throw marker;
      return value;
    };
    const identity = {[Symbol.toPrimitive](hint) {
      return at(`key:${hint}`, hint === 'string' ? 'entry' : 3);
    }};
    const row = {get flag() { return at('flag', flag); }};
    let slice = 0;
    const tokens = new Proxy({}, {get(_, name) {
      if (name !== 'slice') return at('lookup', row);
      const id = ++slice;
      return at(`slice read ${id}`, function (...args) {
        assert.equal(this, tokens);
        return at(`slice call ${id}`, id === 2 ? second : args.map(arg => arg === identity ? 'original key' : arg));
      });
    }});
    const state = {
      get tokens() { return at('tokens', tokens); },
      get index() { return at('index', key === 'object' ? identity : key); },
      prepare() { assert.equal(this, state); at('prepare'); },
    };
    try {
      return {trace, result: run(state)};
    } catch (error) {
      assert.equal(error, marker);
      return {trace, threw: true};
    }
  }
  let comparisons = 0;
  for (const [name, prepare, end] of programs) {
    const source = `export function run(source) {
      const tokens = source.tokens, index = source.index;
      ${prepare}
      const next = index + (tokens[index].flag ? 1 : 0);
      const start = tokens.slice(0, ${end});
      const rest = tokens.slice(next) ?? [];
      return {start, rest};
    }`;
    const expected = (await import(`data:text/javascript,${encodeURIComponent(source)}`)).run;
    const input = join(root, `${name}.js`);
    writeFileSync(input, source);
    for (const api of [18, 24]) for (const opt of [0, 1, 2]) {
      const label = `${name}-API${api}-O${opt}`;
      const output = join(root, label);
      const abc = `${output}.abc`;
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', `--target-api-version=${api}`,
        `--opt-level=${opt}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--debug-artifacts', '--workers', '8']);
      const records = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8')).records.filter(r => r.source_status !== 2);
      assert.equal(records.length, 1);
      const [record] = records;
      assert.equal(record.source_status, 0, `${label}: ${JSON.stringify(record.source_failure)}`);
      const actual = (await import(pathToFileURL(join(output, record.source)))).run;
      for (const key of [0, 2, '2', 'object']) for (const flag of [false, true, 'truthy'])
        for (const second of [undefined, null, false, []]) {
          const original = observe(expected, key, flag, second, null);
          for (const fault of [null, ...original.trace]) {
            assert.deepEqual(observe(actual, key, flag, second, fault), observe(expected, key, flag, second, fault),
              `${label}/${key}/${flag}/${fault}`);
            comparisons++;
          }
        }
    }
  }
  return comparisons;
}

async function checkPriorJointOperands() {
  const module = 'export let owner; export function bind(value) { owner = value; }';
  function observe(run, bind, shape, fault) {
    const trace = [];
    const marker = new Error('sentinel');
    const at = (name, value) => {
      trace.push(name);
      if (name === fault) throw marker;
      return value;
    };
    const meter = Object.fromEntries(Array.from({length: 3}, (_, index) => [
      'value' + index, function () {
        assert.equal(this, meter);
        return at('value ' + index, {
          toString() { return at('conversion ' + index, String(index)); },
        });
      },
    ]));
    let selected = shape === 'missing value' ? undefined : meter;
    const feed = {
      getValue() { assert.equal(this, feed); return at('get value', selected); },
    };
    const source = {
      getFeed() { assert.equal(this, source); return at('get feed', shape === 'missing feed' ? null : feed); },
      get separate() { return at('separate', shape === 'separate'); },
      after() { at('after'); },
    };
    const owner = {
      get consume() {
        // The earlier Phi must still read the value obtained before lookup.
        selected = null;
        return at('consume lookup', function (fields) {
          assert.equal(this, owner);
          return at('consume call', fields);
        });
      },
      get build() {
        Object.defineProperty(owner, 'consume', {value() { throw new Error('second lookup'); }});
        return at('build lookup', function (key, value) {
          assert.equal(this, owner);
          return at('build ' + key, [key, value]);
        });
      },
      send(result) { assert.equal(this, owner); return at('send', result); },
    };
    bind(owner);
    try {
      return {trace, result: run(source)};
    } catch (error) {
      assert.equal(error, marker);
      return {trace, threw: true};
    }
  }
  const programs = [
    {name: 'saved-array', count: 3},
    {name: 'saved-object', count: 2, object: true},
    {name: 'saved-before-split', count: 3, split: true},
    {name: 'saved-inside-argument', count: 2, inside: true},
  ];
  let comparisons = 0;
  for (const {name, count, object, split, inside} of programs) {
    const argumentsList = Array.from({length: count}, (_, i) =>
      `owner.build("field${i}", ${inside ? 'source.getFeed()?.getValue()' : 'saved'}?.value${i}().toString() ?? "-1")`);
    const argument = object ? '{' + argumentsList.map((value, i) => `field${i}: ${value}`).join(', ') + '}' :
      '[' + argumentsList.join(', ') + ']';
    const source = `import {owner} from "./prior-owner.mjs";
      export function collect(source) {
        ${inside ? '' : 'if (!source.getFeed()?.getValue()) return null; const saved = source.getFeed()?.getValue();'}
        ${split ? 'if (source.separate) source.after();' : ''}
        const result = owner.consume(${argument});
        return owner.send(result);
      }`;
    const original = join(root, name + '.mjs');
    const input = join(root, name + '.js');
    const originalModule = join(root, 'prior-owner.mjs');
    writeFileSync(originalModule, module);
    writeFileSync(original, source);
    writeFileSync(input, source);
    const expected = (await import(pathToFileURL(original))).collect;
    const bindExpected = (await import(pathToFileURL(originalModule))).bind;
    for (const opt of [0, 1, 2]) {
      const label = `${name}-O${opt}`;
      const output = join(root, label);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--target-api-version=18',
        `--opt-level=${opt}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--debug-artifacts', '--workers', '8']);
      const records = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8')).records;
      const record = records.find(item => item.source_status !== 2);
      assert.ok(record?.source_complete, `${label}: ${JSON.stringify(record?.source_failure)}`);
      const emitted = join(output, record.source);
      const emittedModule = join(dirname(emitted), 'prior-owner.mjs');
      writeFileSync(emittedModule, module);
      const actual = (await import(pathToFileURL(emitted))).collect;
      const bindActual = (await import(pathToFileURL(emittedModule))).bind;
      for (const shape of ['present', 'separate', 'missing feed', 'missing value']) {
        const result = observe(expected, bindExpected, shape, null);
        for (const fault of [null, ...new Set(result.trace)]) {
          assert.deepEqual(observe(actual, bindActual, shape, fault), observe(expected, bindExpected, shape, fault),
            `${label}/${shape}/${fault}`);
          comparisons++;
        }
      }
    }
  }
  return comparisons;
}

async function checkDiscardedNestedArgument() {
  const forms = {
    comma: '(view.isTouchStyle, 8)',
    twoPrefixes: '(view.isTouchStyle, view.secondStyle, 8)',
    equalBranches: 'view.isTouchStyle ? 8 : 8',
    ordinaryArgument: 'view.isTouchStyle ? 8 : 16',
  };
  const observe = (run, condition, fault) => {
    const events = [];
    const marker = {};
    let reads = 0;
    const at = (label, value) => {
      events.push(label);
      if (label === fault) throw marker;
      return value;
    };
    const target = {get padding() {
      return at('outer lookup', function (options) {
        assert.equal(this, target);
        return at('outer call', options);
      });
    }};
    const metrics = {get vp() {
      const snapshot = reads;
      return at('inner lookup ' + snapshot, function (value) {
        assert.equal(this, metrics);
        return at('inner call ' + snapshot, snapshot * 32 + value);
      });
    }};
    const readStyle = () => {
      Object.defineProperty(target, 'padding', {value() { assert.fail('reloaded outer callee'); }});
      return at('condition ' + ++reads, condition);
    };
    const view = {get isTouchStyle() { return readStyle(); }, get secondStyle() { return readStyle(); }};
    try {
      return {events, value: run(target, metrics, view)};
    } catch (error) {
      assert.equal(error, marker);
      return {events, fault};
    }
  };
  let comparisons = 0;
  const load = text => import('data:text/javascript,' + encodeURIComponent(text));
  for (const [name, argument] of Object.entries(forms)) {
    const source = `export function render(target, metrics, view) {
      return target.padding({start: metrics.vp(view.isTouchStyle ? 9 : 4), end: metrics.vp(${argument})});
    }`;
    const original = (await load(source)).render;
    if (name === 'comma') {
      for (const replacement of ['end: metrics.vp(8)', 'end: (view.isTouchStyle, metrics.vp(8))']) {
        const changed = source.replace('end: metrics.vp((view.isTouchStyle, 8))', replacement);
        assert.notEqual(changed, source);
        assert.notDeepEqual(observe((await load(changed)).render, true, null), observe(original, true, null));
      }
    }
    const input = join(root, `discarded-nested-${name}.js`);
    writeFileSync(input, source);
    for (const opt of [0, 1, 2]) {
      const output = join(root, `discarded-nested-${name}-O${opt}`);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--target-api-version=18',
        `--opt-level=${opt}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--debug-artifacts', '--workers', '8']);
      const records = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8')).records;
      const record = records.find(item => item.source_status !== 2);
      assert.ok(record?.source_complete, `${name}-O${opt} ${JSON.stringify(record?.source_failure)}`);
      const recovered = (await load(readFileSync(join(output, record.source), 'utf8'))).render;
      for (const condition of [false, true]) {
        const expected = observe(original, condition, null);
        for (const fault of [null, ...expected.events]) {
          assert.deepEqual(observe(recovered, condition, fault), observe(original, condition, fault),
            `${name}-O${opt}/${condition}/${fault}`);
          ++comparisons;
        }
      }
    }
  }
  return comparisons;
}

try {
  const discardedNestedArgumentCases = await checkDiscardedNestedArgument();
  let cases = 0;
  for (const [name, body] of Object.entries(variants)) {
    const imported = name === 'sharedJoinModule';
    const source = `${imported ? 'import modes from "./modes.mjs";\n' : ''}
      export function send(target, state, key, select, recover, chain) { ${body} }`;
    const original = join(root, name + '.mjs');
    writeFileSync(original, source);
    if (imported) writeFileSync(join(root, 'modes.mjs'), modeModule);
    const expected = (await import(pathToFileURL(original))).send;
    if (name === 'guardedMemberSpine') {
      const load = async text => (await import('data:text/javascript,' + encodeURIComponent(text))).send;
      const lateLookup = await load(source.replace(body, `const value = ${guardedSpine}; return target.emit(value, key);`));
      const extraGuard = await load(source.replace(".add('second'", "?.add('second'"));
      assert.notDeepEqual(observe(lateLookup, 'all present', 'ok', 'replace member'),
        observe(expected, 'all present', 'ok', 'replace member'));
      assert.notDeepEqual(observe(extraGuard, 'no selected', 'ok', null),
        observe(expected, 'no selected', 'ok', null));
    }
    const input = join(root, name + '.js');
    writeFileSync(input, source);
    for (const optimization of [0, 1, 2]) {
      const output = join(root, `${name}-O${optimization}`);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--target-api-version=12',
        `--opt-level=${optimization}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--debug-artifacts', '--workers', '8', '--value-source']);
      const records = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8')).records;
      const record = records.find(item => item.source_status !== 2);
      assert.ok(record?.source_complete, `${name}-O${optimization} ${JSON.stringify(record?.source_failure)}`);
      const emitted = join(output, record.source);
      if (imported) writeFileSync(join(dirname(emitted), 'modes.mjs'), modeModule);
      const actual = (await import(pathToFileURL(emitted))).send;
      const faults = name.startsWith('completedReference') || name === 'nestedReference' ?
        [null, 'lookup key', 'active', 'add getter 0', 'add call 0', 'select', 'enabled', 'emit', 'saved conversion', 'replace', 'call'] :
        name === 'retainedArm' ? [null, 'enabled', 'image', 'indexOf getter', 'indexOf',
        'split getter', 'split', 'split item', 'image conversion', 'prefix', 'last', 'label'] :
        name.startsWith('guarded') ? [null, 'emit', 'chain head', 'chain tail', 'method key',
          'add getter 0', 'add call 0', 'add getter 1', 'add call 1', 'lookup key', 'replace member', 'call'] :
        name.startsWith('computedOptional') ? [null, 'emit', 'table', 'entry', 'selected', 'lookup key',
        'key', 'replace member', 'computed entry', 'computed present', 'select', 'call'] :
        name.startsWith('predicatePrefix') ? [null, 'emit', 'enabled', 'index', 'lookup getter', 'lookup key',
        'lookup call', 'replace lookup', 'default getter', 'construct', 'side', 'select', 'replace', 'call'] :
        name.startsWith('staged') ? [null, 'emit', 'select', 'replace', 'index', 'lookup getter',
        'lookup key', 'lookup call', 'replace lookup', 'mark', 'dark', 'dark result', 'light result', 'call'] :
        name.startsWith('sharedJoin') ? [null, 'emit', 'select', 'replace', 'active', 'first', 'head',
          'table', 'key', 'entry', 'selected', 'code', 'lookup key', 'replace member', 'replace chain',
          'add getter 0', 'add call 0', 'add getter 1', 'add call 1', 'call'] :
        [null, 'emit', 'head', 'key', 'entry', 'code', 'select', 'label', 'call', 'replace',
        'add getter 0', 'add call 0', 'add getter 1', 'add call 1', 'add getter 2', 'add call 2', 'replace chain'];
      for (const shape of ['all present', 'no first', 'no table', 'no row', 'no selected'])
        for (const code of [undefined, null, false, 0, '', 'ok'])
          for (const fault of faults) {
            assert.deepEqual(observe(actual, shape, code, fault), observe(expected, shape, code, fault),
              `${name}/O${optimization}/${shape}/${String(code)}/${fault}`);
            cases++;
          }
    }
  }
  console.log(JSON.stringify({cases, discardedNestedArgumentCases, objectMemberCases: await checkObjectMemberReference(), siblingCases: await checkSiblingOperands(),
    publishedSiblingCases: await checkPublishedSiblingOperands(),
    phasedGuardedArguments: await checkPhasedGuardedArguments(), lateGuardedReads: await checkLateGuardedRead(),
    nestedFallbackOperands: await checkNestedFallbackOperands(),
    composedEarlierArguments: await checkComposedEarlierArguments(), earlierSelections: await checkEarlierSelections(),
    completedSelectionSnapshots: await checkCompletedSelectionSnapshots(), spreadOperands: await checkSpreadOperands(),
    restoredSnapshotPrefixes: await checkRestoredSnapshotPrefixes(),
    priorJointOperands: await checkPriorJointOperands()}));
} finally {
  rmSync(root, {recursive: true, force: true});
}
