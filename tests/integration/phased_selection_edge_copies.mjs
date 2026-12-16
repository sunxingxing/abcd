// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';

const [structure, compiler] = process.argv.slice(2);
const root = mkdtempSync(join(tmpdir(), 'abcd-selection-edge-copies-'));
const cases = [
  ['one', 'result || (a = nextA, "")'],
  ['many', 'result || (a = nextA, b = nextB, c = nextC, "")'],
  ['both-arms', 'result ? (a = nextB, "yes") : (a = nextA, b = nextB, "no")'],
  ['caught', 'result || (a = nextA, "")', true],
  ['caught-many', 'result || (a = nextA, b = nextB, c = nextC, "")', true],
  ['caught-and', 'result && (a = nextA, "yes")', true],
  ['caught-nullish', 'result ?? (a = nextA, "")', true],
  ['caught-later-value', 'result || (a = nextA, "")', true, ', "tail"'],
];
const reason = new Error('fixture fault');
const load = source => import('data:text/javascript,' + encodeURIComponent(source));

function compile(source, output, api, opt) {
  execFileSync(compiler, ['--module', '--merge-abc', '--extension=js',
    `--target-api-version=${api}`, `--opt-level=${opt}`, `--output=${output}`, source]);
}

async function observe(probe, condition, failure, replacement, original, updates) {
  const events = [];
  const step = name => {
    events.push(name);
    if (name === failure) throw reason;
  };
  function invoke(tag, arg, tail) {
    step('invoke');
    assert.equal(this, receiver);
    return [tag, arg, tail, this.marker];
  }
  const receiver = {
    marker: 'receiver',
    get log() {
      step('getter');
      if (replacement) Object.defineProperty(this, 'log', {value() {
        throw new Error('re-read the member');
      }});
      return invoke;
    },
  };
  const query = () => Promise.resolve().then(() => {
    step('resume');
    return condition;
  });
  try {
    const result = await probe(receiver, query, ...original, ...updates);
    return {events, result};
  } catch (error) {
    assert.equal(error, reason);
    return {events, threw: true};
  }
}

function observeOperandStages(run, branch, fault, replacement, initialize) {
  const events = [];
  const initial = {}, prior = {}, next = {}, later = {};
  const expected = {};
  const step = (event, value) => {
    events.push(event);
    if (event === fault) throw reason;
    return value;
  };
  const actual = {
    get ready() { return step('ready', initialize); },
    get start() { return step('initial', initial); },
    get first() { return step('first', 9); },
    get actual() { return step('actual', branch ? expected : {}); },
    get read() { return step('earlier selection', branch); },
    get left() { return step('left condition', branch); },
    get right() { return step('right condition', initialize); },
    get after() { return step('new snapshot', later); },
    get tail() { return step('tail', 13); },
  };
  const compare = { get target() { return step('target', expected); } };
  const receiver = {
    get emit() {
      if (replacement) Object.defineProperty(this, 'emit', {value() { assert.fail('Read the callee twice'); }});
      return step('getter', function (...args) {
        assert.equal(this, receiver);
        const argument = args[1] === yes ? 'yes' : args[1] === no ? 'no' : args[1];
        return step('invoke', {first: args[0], argument});
      });
    },
  };
  const value = label => ({
    [Symbol.toPrimitive](hint) {
      assert.equal(hint, 'default');
      return step('coerce', label);
    },
  });
  const yes = value('yes'), no = value('no');
  const result = run(receiver, actual, compare, next, prior, yes, no);
  if (!Array.isArray(result)) return {events, result};
  assert.equal(result[1], reason);
  assert.ok(result[0] === initial || result[0] === prior || result[0] === next || result[0] === later);
  return {events, caught: result[0] === initial ? 'initial' : result[0] === prior ? 'prior' : result[0] === next ? 'next' : 'later'};
}

async function checkOperandStages() {
  let comparisons = 0;
  const choice = condition => `(${condition} ? (saved = next, yes) : (saved = prior, no))`;
  const select = choice('data.actual === env.target');
  const conversion = '"status: " + ' + select;
  const earlier = condition => `("state=" + !data.read + "; " + ${choice(condition)}) + ""`;
  const bothApis = {apis: [12, 18]};
  const unoptimized = {apis: [12, 18], levels: [0, 1]};
  for (const [name, argument, {apis = [18], levels = [0, 1, 2], snapshotChanges = false} = {}] of [
    ['reference-argument', select],
    ['reference-conversion', conversion],
    ['reference-suffix', `(${conversion}) + ""`],
    ['reference-several-effects', `((${conversion}) + "!") + "."`],
    ['reference-numeric-suffix', `(${conversion}) * 2`],
    ['reference-getter-suffix', `(${conversion}) + data.tail`],
    ['reference-new-snapshot', `(${conversion}) + (saved = data.after, data.tail)`, {snapshotChanges: true}],
    ['earlier-selection', earlier('data.actual === env.target'), bothApis],
    ['nested-choice', earlier('(data.left ? data.right : env.target)'), bothApis],
    ['nested-or', earlier('(data.left || data.right)'), unoptimized],
    ['nested-and', earlier('(data.left && data.right)'), unoptimized],
    ['nested-new-snapshot', earlier('(data.left || (saved = data.after, data.right))'),
      {snapshotChanges: true, ...bothApis}],
  ]) {
    const source = `export function run(service, data, env, next, prior, yes, no) {
      let saved = prior;
      try {
        if (data.ready) saved = data.start;
        return service.emit(data.first, ${argument});
      } catch (error) { return [saved, error]; }
    }`;
    const original = (await load(source)).run;
    const input = join(root, name + '.js');
    writeFileSync(input, source);
    for (const api of apis) for (const opt of levels) {
      const label = `${name}-${api}-O${opt}`;
      const prefix = join(root, label);
      compile(input, prefix + '.abc', api, opt);
      execFileSync(structure, [prefix + '.abc', prefix, '--debug-artifacts']);
      const manifest = JSON.parse(readFileSync(join(prefix, 'manifest.json'), 'utf8'));
      const record = manifest.records.find(entry => entry.source_status !== 2);
      const explicit = snapshotChanges && !record.source_complete;
      assert.equal(record.source_status, explicit ? 5 : 0, label);
      const text = readFileSync(join(prefix, record.source ?? record.approximate_source), 'utf8');
      if (explicit) assert.match(text, /Reflect\.apply/);
      const recovered = (await load(text)).run;
      for (const branch of [false, true]) for (const replacement of [false, true]) {
        for (const initialize of [false, true]) {
          for (const fault of [null, 'ready', 'initial', 'getter', 'first', 'actual', 'target', 'coerce',
            'new snapshot', 'tail', 'earlier selection', 'left condition', 'right condition', 'invoke']) {
            const args = [branch, fault, replacement, initialize];
            assert.deepEqual(observeOperandStages(recovered, ...args), observeOperandStages(original, ...args),
              JSON.stringify({label, branch, fault, replacement, initialize}));
            comparisons++;
          }
        }
      }
    }
  }
  return comparisons;
}

async function checkSharedNestedArm() {
  let comparisons = 0;
  for (const [name, operator, use] of [
    ['field-and', '&&', 'return {head: data.head, status: PICK, tail: data.tail};'],
    ['field-or', '||', 'return {head: data.head, status: PICK, tail: data.tail};'],
    ['array-result', '&&', 'const item = {head: data.head, status: PICK}; return [item, data.tail];'],
    ['private-pick', '||', 'const status = PICK; return {head: data.head, status, tail: data.tail};'],
  ]) {
    const pick = `(data.first > threshold ${operator} data.second < threshold) ? "normal" :
      data.third > threshold ? "success" : "failure"`;
    const source = `export function run(data, threshold, recover) {
      try { ${use.replace('PICK', pick)} }
      catch (error) { return recover(error); }
    }`;
    const original = (await load(source)).run;
    const input = join(root, name + '.js');
    writeFileSync(input, source);
    for (const opt of [0, 1, 2]) {
      const prefix = join(root, `${name}-O${opt}`);
      compile(input, prefix + '.abc', 18, opt);
      execFileSync(structure, [prefix + '.abc', prefix, '--debug-artifacts']);
      const manifest = JSON.parse(readFileSync(join(prefix, 'manifest.json'), 'utf8'));
      const record = manifest.records.find(entry => entry.source_status !== 2);
      assert.ok(record?.source_complete, `${name}/O${opt} ${JSON.stringify(record?.source_failure)}`);
      const recovered = (await load(readFileSync(join(prefix, record.source), 'utf8'))).run;
      const observe = (run, first, second, third, fault) => {
        const events = [];
        const step = (event, value) => {
          events.push(event);
          if (event === fault) throw reason;
          return value;
        };
        const result = run({
          get head() { return step('head', 7); },
          get first() { return step('first', first); },
          get second() { return step('second', second); },
          get third() { return step('third', third); },
          get tail() { return step('tail', 9); },
        }, 0, error => { assert.equal(error, reason); events.push('caught'); return 'caught'; });
        return {events, result};
      };
      for (const first of [-1, 1]) for (const second of [-1, 1]) for (const third of [-1, 1]) {
        for (const fault of [null, 'head', 'first', 'second', 'third', 'tail']) {
          const args = [first, second, third, fault];
          assert.deepEqual(observe(recovered, ...args), observe(original, ...args),
            JSON.stringify({name, opt, first, second, third, fault}));
          ++comparisons;
        }
      }
    }
  }
  return comparisons;
}

async function checkEarlierArmOperand() {
  const cases = [
    ['nested-suffix', 'data.head + (data.choice ?? fallback.empty) + data.tail'],
    ['nested-branches', 'data.head + ((current = data.choice) === undefined ? fallback.missing : ' +
      '(current === null ? fallback.empty : current))'],
    ['optional-suffix', 'data.head + (data.choice?.value ?? fallback.empty) + data.tail'],
  ];
  const observe = (run, branch, missing, fault) => {
    const events = [];
    const step = (event, value) => {
      events.push(event);
      if (event === fault) throw reason;
      return value;
    };
    const head = {[Symbol.toPrimitive]() { return step('coerce', 'head'); }};
    const choice = {
      get value() { return step('nested lookup', ':present'); },
      [Symbol.toPrimitive]() { return step('coerce choice', ':present'); },
    };
    const data = {
      get head() { return step('head', head); },
      get choice() { return step('choice', missing === 'null' ? null : missing === 'undefined' ? undefined : choice); },
      get tail() { return step('tail', ':tail'); },
    };
    const prior = {};
    const fallback = value => {
      assert.equal(value, prior);
      return step('other arm', ':other');
    };
    Object.defineProperties(fallback, {
      missing: {get() { return step('missing', ':missing'); }},
      empty: {get() { return step('empty', ':empty'); }},
    });
    const producer = {get emit() {
      return step('lookup', function (value) {
        assert.equal(this, producer);
        return step('call', value);
      });
    }};
    const result = run(branch, data, producer, fallback, prior);
    if (Array.isArray(result)) {
      assert.equal(result[0], prior);
      assert.equal(result[1], reason);
    }
    return {events, caught: Array.isArray(result), value: Array.isArray(result) ? undefined : result};
  };
  let comparisons = 0;
  for (const [name, expression] of cases) {
    const source = `export function run(flag, data, dest, fallback, prior) {
      let current;
      try { return dest.emit(flag ? ${expression} : fallback(prior)); }
      catch (error) { return [prior, error]; }
    }`;
    const original = (await load(source)).run;
    const input = join(root, name + '.js');
    writeFileSync(input, source);
    for (const api of [12, 18, 24]) for (const opt of [0, 1, 2]) {
      const label = `${name}-${api}-O${opt}`;
      const output = join(root, label);
      compile(input, output + '.abc', api, opt);
      execFileSync(structure, [output + '.abc', output, '--debug-artifacts', '--workers', '8']);
      const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = manifest.records.find(entry => entry.source_status !== 2);
      assert.ok(record?.source_complete, `${label} ${JSON.stringify(record?.source_failure)}`);
      const recovered = (await load(readFileSync(join(output, record.source), 'utf8'))).run;
      for (const branch of [false, true]) for (const missing of ['null', 'undefined', 'present']) {
        for (const fault of [null, 'lookup', 'head', 'choice', 'nested lookup', 'missing', 'empty',
          'coerce', 'coerce choice', 'tail', 'other arm', 'call']) {
          const args = [branch, missing, fault];
          assert.deepEqual(observe(recovered, ...args), observe(original, ...args),
            JSON.stringify({label, branch, missing, fault}));
          ++comparisons;
        }
      }
    }
  }
  return comparisons;
}

async function checkForwardedParallelPhis() {
  const observe = (run, branch, modelKind, fault) => {
    const events = [];
    const step = (name, value) => {
      events.push(name);
      if (name === fault) throw reason;
      return value;
    };
    const dimension = name => ({[Symbol.toPrimitive]() { return step(name + '-coercion', name); }});
    const model = modelKind === 'object' ? {
      get width() { return step('width', dimension('width')); },
      get height() { return step('height', dimension('height')); },
    } : modelKind === 'null' ? null : undefined;
    const receiver = {get note() {
      step('callee');
      Object.defineProperty(receiver, 'note', {value() { assert.fail('Read the callee twice'); }});
      return function (prefix, input) {
        assert.equal(this, receiver);
        return step('invoke', [prefix, input]);
      };
    }};
    const hooks = {condition: branch, left: 'left', right: 'right', other: 'other',
      get prefix() { return step('prefix', 'tag'); },
      caught(error, value, saved) {
        assert.equal(error, reason);
        return step('catch', [value, saved]);
      }};
    return {events, result: run(receiver, model, hooks, 'prior')};
  };
  let comparisons = 0;
  for (const [name, assign, sourceValue, equivalent] of [
    ['parallel', 'saved = value;', 'value', true],
    ['copy-chain', 'const alias = value; saved = alias;', 'value', true],
    ['different', 'saved = hooks.other;', 'prior', false],
  ]) {
    const source = `export function run(receiver, model, hooks, prior) {
      let value = model, saved = prior;
      if (hooks.condition) { value = hooks.left; ${assign} } else { value = hooks.right; ${assign} }
      try {
        const sent = receiver.note(hooks.prefix, "[" + model?.width + "," +
          (model === null ? undefined : (saved = ${sourceValue}, model === undefined ? undefined : model.height)) + "]");
        return [sent, saved, value];
      } catch (error) { return hooks.caught(error, value, saved); }
    }`;
    const input = join(root, name + '.js');
    const out = join(root, name);
    writeFileSync(input, source);
    compile(input, out + '.abc', 24, 2);
    execFileSync(structure, [out + '.abc', out, '--workers', '8', '--debug-artifacts']);
    const record = JSON.parse(readFileSync(join(out, 'manifest.json'), 'utf8')).records
      .find(entry => entry.source_status !== 2);
    const original = (await load(source)).run;
    // On the second throwing read, this variant has genuinely replaced the
    // saved value. It may be published only if that assignment is preserved.
    assert.deepEqual(observe(original, true, 'object', 'height').result,
      ['left', equivalent ? 'left' : 'prior']);
    assert.equal(record.source_status, equivalent ? 0 : 5, name);
    const text = readFileSync(join(out, record.source ?? record.approximate_source), 'utf8');
    if (!equivalent) assert.match(text, /APPROXIMATE.*Reflect\.apply/);
    const recovered = (await load(text)).run;
    for (const branch of [false, true]) for (const model of ['null', 'undefined', 'object']) {
      for (const fault of [null, 'callee', 'prefix', 'width', 'width-coercion', 'height', 'height-coercion', 'invoke']) {
        const args = [branch, model, fault];
        assert.deepEqual(observe(recovered, ...args), observe(original, ...args), JSON.stringify({name, args}));
        ++comparisons;
      }
    }
  }
  return comparisons;
}

try {
  let comparisons = 0;
  for (const [name, selected, caught, suffix = ''] of cases) {
    const body = `
      const result = await query();
      const returned = target.log("tag", ${selected}${suffix});
      return [returned, a, b, c];
    `;
    const source = `export async function probe(target, query, a, b, c, nextA, nextB, nextC) {
      ${caught ? `try { ${body} } catch (error) { return [error, a, b, c]; }` : body}
    }`;
    const original = (await load(source)).probe;
    const input = join(root, name + '.js');
    writeFileSync(input, source);
    for (const api of [12, 18]) for (const opt of [0, 1, 2]) {
      const prefix = join(root, `${name}-API${api}-O${opt}`);
      compile(input, prefix + '.abc', api, opt);
      execFileSync(structure, [prefix + '.abc', prefix, '--value-source']);
      const manifest = JSON.parse(readFileSync(join(prefix, 'manifest.json'), 'utf8'));
      const record = manifest.records.find(record => record.source_status !== 2);
      assert.ok(record?.source_complete,
        `${name}/${api}/O${opt} ${JSON.stringify(record?.source_failure ?? record?.source_causes)}`);
      const path = join(prefix, record.source);
      const output = readFileSync(path, 'utf8');
      const restored = (await load(output)).probe;
      const roundtrip = prefix + '-roundtrip.js';
      writeFileSync(roundtrip, output);
      compile(roundtrip, prefix + '-roundtrip.abc', api, opt);
      for (const condition of [0, false, '', undefined, null, 9, {test: true}]) {
        for (const failure of [null, 'resume', 'getter', 'invoke']) {
          for (const replacement of [false, true]) {
            const args = [condition, failure, replacement, [1, 2, 3], [0, 9, 1]];
            assert.deepEqual(await observe(restored, ...args), await observe(original, ...args),
              `${name}/${api}/O${opt}/${failure}`);
            ++comparisons;
          }
        }
      }
    }
  }
  console.log(JSON.stringify({comparisons, stagedOperandComparisons: await checkOperandStages(),
    sharedNestedArmComparisons: await checkSharedNestedArm(),
    earlierArmOperandComparisons: await checkEarlierArmOperand(),
    forwardedParallelPhiComparisons: await checkForwardedParallelPhis()}));
} finally {
  rmSync(root, {recursive: true, force: true});
}
