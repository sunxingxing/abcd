// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import { execFileSync } from 'node:child_process';
import { mkdtempSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { join } from 'node:path';
import { pathToFileURL } from 'node:url';

const [engine, compiler] = process.argv.slice(2);
const call = `target.getInstance(input.model, {
  layoutWidth: width || input.width,
  onEvent: () => input.event(),
  onJsAPIEvent: value => input.api(value),
})`;
const observe = 'input.first(list); return list;';
const variants = {
  single: `const list = [${call}]; ${observe}`,
  firstCall: `const list = [${call}, input.after()]; ${observe}`,
  twoCalls: `const list = [${call}, ${call}]; ${observe}`,
  laterAwait: `const list = [${call}];
    if (input.flag) await input.standby(list); ${observe}`,
  awaitElement: `const list = [input.before(),
    input.flag ? await input.left() : input.right(), input.after()]; ${observe}`,
  objectElement: `const list = [{key: 'first', value: input.before()},
    input.flag ? await input.left() : input.right(), input.after()]; ${observe}`,
  loop: `let result;
    for (let i = 0; i < 3; i++) {
      const list = [${call}, input.after()]; input.first(list); result = list;
    }
    return result;`,
  nestedHandler: `try { const list = [${call}]; ${observe} }
    catch (error) { input.inner(error); throw error; }`,
};
const optimizedVariants = {
  firstOptional: `const list = await target.submit([input.optional?.(), input.after()]); ${observe}`,
  middleOptional: `const list = await target.submit([input.before(), input.optional?.(), input.after()]); ${observe}`,
};

async function exercise(run, flag, width, fails, hostile = false) {
  let trace = '';
  let count = 0;
  let first;
  let awaited;
  let setterHits = 0;
  const failure = {};
  const model = {};
  const event = name => {
    trace += name + ';';
    if (++count === fails) throw failure;
  };
  const target = {};
  const invoke = function (value, options) {
    if (this !== target || value !== model) throw new Error('wrong Reference');
    event('call');
    options.onEvent();
    options.onJsAPIEvent(options.layoutWidth);
    return options.layoutWidth;
  };
  const replacement = function (value, options) {
    event('replacement');
    return invoke.call(this, value, options);
  };
  Object.defineProperty(target, 'getInstance', {
    configurable: true, get() { event('callee'); return invoke; },
  });
  const submit = function (list) {
    assert.equal(this, target);
    event('submit');
    return list;
  };
  Object.defineProperty(target, 'submit', {
    configurable: true, get() { event('submit getter'); return submit; },
  });
  const input = {
    get flag() { event('flag'); return flag; },
    get model() { event('model'); return model; },
    get width() {
      event('width');
      Object.defineProperty(target, 'getInstance', { value: replacement });
      return 17;
    },
    get optional() {
      event('optional getter');
      Object.defineProperty(target, 'submit', {
        value() { throw new Error('member Reference was read again'); },
      });
      if (!flag) return width ? null : undefined;
      return function () {
        assert.equal(this, input);
        event('optional invocation');
        return width;
      };
    },
    event() { event('callback'); },
    api(value) { event('api=' + value); },
    before() { event('before'); return 1; },
    after() { event('after'); return 2; },
    async left() { event('left'); return 3; },
    right() { event('right'); return 4; },
    async standby(list) { event('standby'); awaited = list; },
    first(list) {
      event('expose');
      if (list === first || (awaited && awaited !== list)) throw new Error('wrong array identity');
      first = list;
    },
    inner(error) {
      if (error !== failure) throw error;
      event('inner catch');
    },
    recover(error) {
      if (error !== failure) throw error;
      event('catch');
      return failure;
    },
  };

  // Native own-index definition bypasses the inherited setter. An indexed
  // assignment would call it. Keep array writes out of the observation code.
  if (hostile) Object.defineProperty(Array.prototype, '0', {
    configurable: true, set() { ++setterHits; throw new Error('indexed Set'); },
  });
  let result;
  try { result = await run(target, input, width); }
  finally { if (hostile) delete Array.prototype[0]; }
  assert.equal(setterHits, 0);
  if (result === failure) return { trace, count, completion: 'catch' };
  assert.equal(result, first);
  assert.equal(Object.getPrototypeOf(result), Array.prototype);
  for (let index = 0; index < result.length; ++index) {
    assert.deepEqual(Object.getOwnPropertyDescriptor(result, String(index)), {
      value: result[index], writable: true, enumerable: true, configurable: true,
    });
  }
  return { trace, count, result };
}

async function checkSavedElements(work) {
  for (const [name, body] of Object.entries({
    nested: 'return new Item([new Item(3, -11), new Item(8, -11)], flag ? 2 : 3);',
    optional: 'return new Item([new Item(3, -11), new Item(5, -11), flag?.nest?.x ?? 8], flag ? 2 : 3);',
    shared: 'const one = new Item(3, -11); return new Item([one, one], flag ? 2 : 3);',
  })) {
    const source = `class Item {
      constructor(x, y) { this.x = x; this.y = y; reportElement(x); }
    }
    export function run(flag) { try { flag.go(); ${body} } catch (e) { return e; } }`;
    const original = await import('data:text/javascript,' + encodeURIComponent(source));
    const path = join(work, name + '.js');
    writeFileSync(path, source);
    for (const level of [0, 1, 2]) {
      const out = join(work, name + '-saved-' + level);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=18',
        '--opt-level=' + level, '--output=' + out + '.abc', path]);
      execFileSync(engine, [out + '.abc', out, '--workers', '8', '--debug-artifacts']);
      const record = JSON.parse(readFileSync(join(out, 'manifest.json'))).records.find(r => r.source_status !== 2);
      assert.equal(record.source_status, 0, JSON.stringify({name, level, failure: record.source_failure}));
      const recovered = await import(pathToFileURL(join(out, record.source)));
      for (const missing of [true, false]) for (let fail = 0; fail <= 5; ++fail) {
        const observe = run => {
          const events = [];
          const event = value => { if (events.push(value) === fail) throw 'caught'; };
          globalThis.reportElement = value => event(Array.isArray(value) ? 'outer' : value);
          try {
            const result = run({go() { event('go'); }, get nest() {
              event('nest'); return missing ? null : {x: 9};
            }});
            return [events, JSON.stringify(result), result.x?.[0] === result.x?.[1]];
          } finally {
            delete globalThis.reportElement;
          }
        };
        assert.deepEqual(observe(recovered.run), observe(original.run));
      }
    }
  }
}

async function checkProtectedBuffer(work) {
  const body = `const good = cfg.good(), bad = cfg.bad();
    const values = ['first', item?.nest?.flag ? good : bad, bad,
      gate?.flag ? good : bad, item?.nest?.details?.tag ?? bad];`;
  function observe(run, scenario, failAt, hostile) {
    const failure = new Error('original operation');
    let trace = '', reads = 0;
    const event = (name, value) => {
      trace += name + ';';
      if (++reads === failAt) throw failure;
      return value;
    };
    const cfg = {
      good() { return event('good', 'yes'); },
      bad() { return event('bad', 'no'); },
      fail(error) { assert.equal(error, failure); trace += 'catch;'; return failure; },
    };
    const nest = {
      get flag() { return event('item flag', scenario !== 'false'); },
      get details() { return event('details', scenario === 'missing' ? null : {tag: 'end'}); },
    };
    const item = scenario === 'absent' ? null : {get nest() { return event('nest', nest); }};
    const gate = {get flag() { return event('gate flag', scenario === 'false'); }};
    let result;
    const index = Object.getOwnPropertyDescriptor(Array.prototype, '1');
    if (hostile) Object.defineProperty(Array.prototype, '1', {
      configurable: true, set() { throw new Error('indexed Set'); },
    });
    try { result = run(cfg, item, gate); }
    finally {
      if (hostile) {
        if (index) Object.defineProperty(Array.prototype, '1', index);
        else delete Array.prototype[1];
      }
    }
    const descriptors = Array.isArray(result) ? Object.getOwnPropertyDescriptors(result) : undefined;
    return {trace, reads, result: result === failure ? 'caught' : result, descriptors};
  }

  let count = 0;
  for (const [name, tail] of [['buffer-return', 'values'], ['buffer-call', 'values.join(",")']]) {
    const source = `export function run(cfg, item, gate) {
      try { ${body} return ${tail}; }
      catch (error) { return cfg.fail(error); }
    }`;
    const path = join(work, name + '.js');
    writeFileSync(path, source);
    const original = (await import('data:text/javascript,' + encodeURIComponent(source))).run;
    for (const level of [0, 1, 2]) {
      const out = join(work, name + '-O' + level);
      const abc = out + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=18',
        `--opt-level=${level}`, `--output=${abc}`, path]);
      execFileSync(engine, [abc, out, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(out, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      assert.ok(record?.source_complete, JSON.stringify(record?.source_failure));
      const recovered = (await import(pathToFileURL(join(out, record.source)))).run;
      for (const scenario of ['absent', 'false', 'missing', 'present']) {
        const {reads} = observe(original, scenario, 0, false);
        for (let failAt = 0; failAt <= reads; ++failAt) {
          assert.deepEqual(observe(recovered, scenario, failAt, true),
            observe(original, scenario, failAt, true), `${name}/O${level}/${scenario}/${failAt}`);
          ++count;
        }
      }
    }
  }
  console.log(`${count} protected buffered array comparisons`);
}

const work = mkdtempSync(join(process.cwd(), 'abcd-retained-arrays-'));
try {
  let cases = 0;
  for (const [name, body] of Object.entries({ ...variants, ...optimizedVariants })) {
    const signature = body.includes('await ') ? 'async function' : 'function';
    const source = `export ${signature} run(target, input, width) {
      try { ${body} } catch (error) { return input.recover(error); }
    }`;
    const input = join(work, name + '.js');
    writeFileSync(input, source);
    const original = (await import('data:text/javascript;base64,' + Buffer.from(source).toString('base64'))).run;
    // O0 preserves extra callee/receiver snapshots in the optional-call
    // lowering. These cases exercise the O2 predicate save in a private field.
    for (const level of name in optimizedVariants ? [1, 2] : [0, 1, 2]) {
      const output = join(work, name + '-O' + level);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=12',
        `--opt-level=${level}`, '--output=' + abc, input]);
      execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
      const records = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8')).records;
      const record = records.find(entry => entry.source_status !== 2);
      assert.equal(record.source_status, 0, JSON.stringify({ name, level, failure: record.source_failure }));
      const actual = (await import(pathToFileURL(join(output, record.source)))).run;
      for (const flag of [false, true]) for (const width of [0, 9]) {
        const expected = await exercise(original, flag, width, -1);
        assert.deepEqual(await exercise(actual, flag, width, -1), expected);
        assert.deepEqual(await exercise(actual, flag, width, -1, true), expected);
        cases += 2;
        for (let fail = 1; fail <= expected.count; ++fail) {
          assert.deepEqual(await exercise(actual, flag, width, fail), await exercise(original, flag, width, fail));
          ++cases;
        }
      }
    }
  }
  await checkProtectedBuffer(work);
  await checkSavedElements(work);
  console.log(JSON.stringify({ cases }));
} finally {
  rmSync(work, { recursive: true, force: true });
}
