// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const [engine, compiler] = process.argv.slice(2);
const args = 'input.appId ?? "", outer.map.get(input.notificationType ?? 0) ?? scene.ids.default';
const body = (argumentsText, tail = '[saved, id]') => `
  const saved = input.appId ?? "";
  const id = msg.id(${argumentsText});
  return ${tail};`;
const compare = '!item || item && outer.check(item?.notificationType) === -1';
const compared = (expression) => `export async function run(outer, input) {
  try {
    const item = await outer.prepare(input);
    ${expression}
  } catch (error) { return error; }
}`;
const retainedArm = (awaited, changeDuringArgument = false) => `
export ${awaited ? 'async ' : ''}function run(outer, input) {
  let saved;
  try {
    ${awaited ? 'await outer.prepare(input);' : ''}
    saved = outer.open();
    if (input.enabled) saved = outer.prepareState(saved);
    const allowed = input.gate
      ? outer.resource().translate("key", ${changeDuringArgument
        ? '(saved = outer.open(), input.notificationType ?? "")'
        : 'input.notificationType ?? ""'}).code === outer.expected
      : false;
    outer.report();
    if (allowed) return [saved, true];
    return [saved, false];
  } catch (error) { return [saved, error]; }
}`;
const selectedArgument = 'input.tag !== undefined ? "head" + source.get("x") + "tail" : ""';
const eagerArgument = `"" + (${selectedArgument}) + ""`;
const chain = statements => `export function run(make, input, source, effect) {
  try { ${statements} } catch (error) { return error; }
}`;
const callChains = {
  chainedEager: chain(`return make().m(${eagerArgument}).m("done");`),
  splitEager: chain(`const result = make().m(${eagerArgument}); return result.m("done");`),
  separatedEager: chain(`const result = make().m(${eagerArgument}); effect(); return result.m("done");`),
  chainedDirect: chain(`return make().m(${selectedArgument}).m("done");`),
};
const cases = {
  ...callChains,
  comparison: compared(`return ${compare};`),
  comparisonBranch: compared(`if (${compare}) return input.backup;`),
  retainedArm: retainedArm(false),
  retainedArmAsync: retainedArm(true),
  comparisonUncaught: `export async function run(outer, input) {
    const item = await outer.prepare(input);
    return !item || item && outer.check(item?.notificationType) === outer.expected;
  }`,
  ternaryUncaught: `export async function run(outer, input) {
    await outer.prepare(input);
    return input.appId != null ? outer.check(input.raw?.notificationType) === outer.expected : false;
  }`,
  generatorUncaught: `export function* run(outer, input) {
    const item = yield input;
    return !item || item && outer.check(item?.notificationType) === outer.expected;
  }`,
  awaited: `export async function run(outer, input) { await outer.prepare(input); ${body(args)} }`,
  captured: `export async function run(outer, input) {
    await outer.prepare(input); ${body(args, '() => [saved, id, input.notificationType]')}
  }`,
  conditional: `export async function run(outer, input) {
    await outer.prepare(input);
    ${body('input.gate ? input.appId : scene.ids.left, outer.map.get(input.enabled ? input.notificationType : 0) ?? scene.ids.default')}
  }`,
  caught: `export function run(outer, input) { try { ${body(args)} } catch (error) { return error; } }`,
  backup: `export async function run(outer, input) {
    await outer.prepare(input); ${body(args.replace('scene.ids.default', 'input.backup'))}
  }`,
};
const refusals = {
  retainedArmChangingState: retainedArm(false, true),
  comparisonSnapshot: `export async function run(outer, input) {
    let item = await outer.prepare(input);
    const saved = item;
    try { return !item || item && outer.check((item = null, saved?.notificationType)) === -1; }
    catch (error) { return [item, error]; }
  }`,
  snapshot: `export function run(outer, input) {
    let state = 0;
    try { ${body(args.replace('input.notificationType ?? 0', 'input.enabled ? (state = 1, input.notificationType) : 0'))} }
    catch (error) { return [state, error]; }
  }`,
  outside: `export function run(outer, input) {
    try {
      let key = 0;
      ${body('input.appId ?? "", input.gate ? outer.map.get(input.enabled ? (key = input.notificationType) : key) ?? scene.ids.default : outer.other.get(key)', '[saved, id, key]')}
    } catch (error) { return error; }
  }`,
};
const dataUrl = text => 'data:text/javascript;base64,' + Buffer.from(text).toString('base64');
const moduleKey = 'abcd.phasedNestedCallScope';
const support = dataUrl(`const {msg, scene} = globalThis[Symbol.for(${JSON.stringify(moduleKey)})]; export {msg, scene};`);
const imports = 'import {msg, scene} from "./support.js";\n';
const load = text => import(dataUrl(text.replaceAll('"./support.js"', JSON.stringify(support))));
const runCase = (name, run) => {
  if (name in callChains) return (outer, input) => run(outer.make, input, outer.chainSource, outer.report);
  if (name !== 'generatorUncaught') return run;
  return (outer, input) => {
    const iterator = run(outer, input);
    assert.deepEqual(iterator.next(), {value: input, done: false});
    const returned = iterator.next(input);
    assert.equal(returned.done, true);
    return returned.value;
  };
};
let current;
const msg = {get id() { return current.property(this); }};
const scene = {get ids() { return current.ids; }};
globalThis[Symbol.for(moduleKey)] = {msg, scene};

async function observe(run, values, fault, replace) {
  const [appId, nextId, key, result, enabled, gate] = values;
  const failure = new Error('original exception');
  const trace = [];
  const step = (site, value) => {
    trace.push(site);
    if (site === fault) throw failure;
    return value;
  };
  const originalCall = function(first, second) {
    return step(this === msg ? 'id' : 'wrong id receiver', [first, second]);
  };
  const get = function(value) {
    trace.push(['key', value]);
    return step(this === map ? 'get' : 'wrong map receiver', result);
  };
  const replacedCall = () => step('replacement id', 'replacement');
  const replacedGet = () => step('replacement get', 'replacement');
  const first = {get m() {
    return step('read first', function(value) {
      assert.equal(this, first);
      trace.push(['first argument', value]);
      return step('call first', second);
    });
  }};
  const second = {get m() {
    return step('read second', function(value) {
      assert.equal(this, second);
      return step('call second', value);
    });
  }};
  const chainSource = {get get() {
    return step('read source', function(key) {
      assert.equal(this, chainSource);
      trace.push(['source key', key]);
      return step('call source', {[Symbol.toPrimitive]: () => step('convert source', result)});
    });
  }};
  let check = function(value) {
    trace.push(['checked key', value]);
    return step(this === outer ? 'check' : 'wrong check receiver', enabled ? -1 : 0);
  };
  const map = {get get() { return step('read get', get); }};
  const resource = {
    get translate() {
      return step('read translate', function(name, value) {
        assert.equal(this, resource);
        trace.push(['translate input', name, value]);
        return step('translate', {get code() { return step('read code', result); }});
      });
    },
  };
  let idReads = 0;
  const input = {
    get tag() {
      if (replace) Object.defineProperty(first, 'm', {value: () => step('replacement first', second)});
      return step('tag', gate ? true : undefined);
    },
    get appId() {
      if (replace && idReads === 1) current.property = () => replacedCall;
      return step(`appId ${++idReads}`, idReads === 1 ? appId : nextId);
    },
    get notificationType() {
      if (replace) {
        Object.defineProperty(map, 'get', {value: replacedGet, configurable: true});
        Object.defineProperty(resource, 'translate', {
          value: () => step('replacement translate', {}), configurable: true,
        });
        check = () => step('replacement check', 99);
      }
      return step('notificationType', key);
    },
    get raw() { return step('raw', enabled ? input : undefined); },
    get enabled() { return step('enabled', enabled); },
    get gate() { return step('gate', gate); },
    get backup() { return step('backup', 'backup'); },
  };
  const outer = {
    make() { return step('make', first); },
    chainSource,
    open() { return step('open', 'opened'); },
    prepareState(saved) { return step('prepare state', saved + ' prepared'); },
    resource() { return step('get resource', resource); },
    report() { step('report'); },
    get map() { return step('read map', map); },
    get check() { return step('read check', check); },
    get expected() { return step('read expected', -1); },
    get other() { return step('read other', {get: value => step('other get', value)}); },
    get prepare() {
      return step('read prepare', function(value) {
        return step(this === outer && value === input ? 'prepare' : 'wrong prepare receiver', {
          get then() {
            return step('read then', (resolve, reject) => {
              trace.push('then');
              if (fault === 'then') reject(failure);
              else resolve(gate ? input : appId);
            });
          },
        });
      });
    },
  };
  current = {
    property(receiver) { return step(receiver === msg ? 'read id' : 'wrong id owner', originalCall); },
    get ids() {
      return step('read scene ids', {
        get default() { return step('default scene', 'default'); },
        get left() { return step('left scene', 'left'); },
      });
    },
  };
  const encode = value => {
    if (value === failure) return 'original exception';
    return Array.isArray(value) ? value.map(encode) : value;
  };
  try {
    const output = await run(outer, input);
    return {trace, output: encode(typeof output === 'function' ? output() : output)};
  } catch (error) {
    assert.equal(error, failure);
    return {trace, rejected: true};
  }
}

const inputs = [
  [undefined, 'app', undefined, undefined, true, true],
  ['first', null, null, null, true, false],
  ['', 0, 0, 0, false, true],
  [false, false, false, false, false, false],
  [NaN, NaN, NaN, NaN, true, true],
];
const scratch = mkdtempSync(join(process.cwd(), 'abcd-phased-nested-call-scope-'));
let comparisons = 0;
try {
  for (const [name, bodyText] of Object.entries({...cases, ...refusals})) {
    const source = imports + bodyText;
    const input = join(scratch, `${name}.js`);
    writeFileSync(input, source);
    const original = runCase(name, (await load(source)).run);
    const configs = name in refusals ? [[18, 2]] : [[12, 0], [12, 2], [18, 0], [18, 2]];
    for (const [api, level] of configs) {
      const label = `${name}-api${api}-O${level}`;
      const out = join(scratch, label);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', `--target-api-version=${api}`,
        `--opt-level=${level}`, `--output=${out}.abc`, input]);
      execFileSync(engine, [`${out}.abc`, out, '--debug-artifacts', '--workers', '8']);
      const manifest = JSON.parse(readFileSync(join(out, 'manifest.json'), 'utf8'));
      const [record] = manifest.records.filter(row => row.source_status !== 2);
      if (name in refusals) {
        assert.equal(record.source_status, 3, label);
        assert.equal(record.source_failure.call_reference.kind, 1, label);
        continue;
      }
      assert.equal(record.source_complete, true, `${label}: ${JSON.stringify(record.source_failure)}`);
      const recovered = runCase(name, (await load(readFileSync(join(out, record.source), 'utf8'))).run);
      for (const values of inputs) for (const replace of [false, true]) {
        const expected = await observe(original, values, undefined, replace);
        for (const fault of [undefined, ...new Set(expected.trace.filter(site => typeof site === 'string'))]) {
          assert.deepEqual(await observe(recovered, values, fault, replace),
            await observe(original, values, fault, replace), `${label} ${fault}`);
          ++comparisons;
        }
      }
    }
  }
  const original = (await load(imports + cases.caught)).run;
  const detached = (await load(imports + cases.caught.replace('outer.map.get(', '(0, outer.map.get)('))).run;
  assert.notDeepEqual(await observe(detached, inputs[0]), await observe(original, inputs[0]));
  const chained = runCase('chainedEager', (await load(imports + callChains.chainedEager)).run);
  const chainTrace = (await observe(chained, inputs[0], undefined, true)).trace;
  assert.deepEqual(chainTrace.filter(site => typeof site === 'string'),
    ['make', 'read first', 'tag', 'read source', 'call source', 'convert source', 'call first', 'read second',
      'call second']);
  const failedChain = await observe(chained, inputs[0], 'convert source', true);
  assert.equal(failedChain.output, 'original exception');
  assert(!failedChain.trace.includes('read second'));
  const comparisonSnapshot = (await load(imports + refusals.comparisonSnapshot)).run;
  assert.notEqual((await observe(comparisonSnapshot, inputs[0], 'read check')).output[0], null);
  assert.deepEqual((await observe(comparisonSnapshot, inputs[0], 'notificationType')).output,
    [null, 'original exception']);
  const snapshot = (await load(imports + refusals.snapshot)).run;
  assert.deepEqual((await observe(snapshot, inputs[0], 'notificationType')).output, [1, 'original exception']);
  assert.deepEqual((await observe(snapshot, inputs[0], 'read get')).output, [0, 'original exception']);
  const outside = (await load(imports + refusals.outside)).run;
  assert.equal((await observe(outside, ['a', 'b', 5, null, true, true])).output[2], 5);
  assert.equal((await observe(outside, ['a', 'b', 5, null, true, false])).output[2], 0);
  const retained = (await load(imports + cases.retainedArm)).run;
  const active = ['a', 'b', 5, -1, true, true];
  const skipped = await observe(retained, ['a', 'b', 5, -1, true, false], 'translate', true);
  assert.deepEqual(skipped.output, ['opened prepared', false]);
  assert(!skipped.trace.includes('read translate'));
  const invoked = await observe(retained, active, undefined, true);
  assert.deepEqual(invoked.output, ['opened prepared', true]);
  assert(!invoked.trace.includes('replacement translate'));
  assert(invoked.trace.indexOf('read translate') < invoked.trace.indexOf('notificationType'));
  assert(invoked.trace.indexOf('read expected') < invoked.trace.indexOf('report'));
  assert.deepEqual((await observe(retained, active, 'read code')).output, ['opened prepared', 'original exception']);
  const changed = (await load(imports + refusals.retainedArmChangingState)).run;
  assert.deepEqual((await observe(changed, active, 'read translate')).output,
    ['opened prepared', 'original exception']);
  assert.deepEqual((await observe(changed, active, 'notificationType')).output,
    ['opened', 'original exception']);
  console.log(`${comparisons} phased nested call scope comparisons`);
} finally {
  delete globalThis[Symbol.for(moduleKey)];
  rmSync(scratch, {recursive: true, force: true});
}
