// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const [engine, compiler, build] = process.argv.slice(2);
const directory = mkdtempSync(join(build, 'phased-reference-selection-'));
const argument = '!value.enabled || !(!value.blocked || value.attrs?.kind === types.Mode.Expected) ? "" : value.enabled';
const sourceFor = (prefix, body) =>
  `export ${prefix} run(target, value, types, values) { try { ${body} } catch (e) { return target.failure(e); } }`;
const load = async text =>
  (await import(`data:text/javascript;base64,${Buffer.from(text).toString('base64')}`)).run;

function record(name, text, opt) {
  const input = join(directory, `${name}.js`);
  const abc = join(directory, `${name}.abc`);
  const output = join(directory, name);
  writeFileSync(input, text);
  execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=24',
    `--record-name=${name}`, `--source-file=${name}.js`, `--opt-level=${opt}`, `--output=${abc}`, input]);
  execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
  const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
  const published = records.find(row => row.source_status !== 2);
  return {published, output};
}

async function observe(run, enabled, blocked, attrs, fail, replace, expected) {
  const events = [], marker = {};
  const signal = label => {
    events.push(label);
    if (fail === label) throw marker;
  };
  const target = {
    get send() {
      signal('callee');
      return function (value) {
        assert.equal(this, target);
        signal('invoke');
        events.push(['argument', value]);
        return value;
      };
    },
    failure(error) {
      assert.equal(error, marker);
      signal('catch');
      return fail;
    },
  };
  const value = {
    get enabled() {
      if (replace) Object.defineProperty(target, 'send', {
        value() { assert.fail('callee read after the argument started'); }, configurable: true,
      });
      signal('enabled');
      return enabled;
    },
    get blocked() { signal('blocked'); return blocked; },
    get attrs() {
      signal('attrs');
      if (attrs === 'null') return null;
      if (attrs === 'undefined') return undefined;
      return {get kind() { signal('kind'); return attrs === 'null value' ? null : 9; }};
    },
  };
  const types = {
    get Mode() {
      signal('Mode');
      return {get Expected() { signal('Expected'); return expected; }};
    },
  };
  const result = await run(target, value, types, [value]);
  return {value: result === target ? "target" : result, events};
}

async function compare(published, output, source, name) {
  assert.equal(published.source_status, 0, `${name} ${JSON.stringify(published.source_failure)}`);
  const original = await load(source);
  const recovered = await load(readFileSync(join(output, published.source), 'utf8'));
  for (const enabled of [false, true])
    for (const blocked of [false, true])
      for (const attrs of ['null', 'undefined', 'null value', 'object'])
        for (const fail of ['', 'callee', 'enabled', 'blocked', 'attrs', 'kind', 'Mode', 'Expected', 'invoke'])
          for (const replace of [false, true])
            for (const expected of [-1, 9]) {
              const input = [enabled, blocked, attrs, fail, replace, expected];
              assert.deepEqual(await observe(recovered, ...input), await observe(original, ...input),
                `${name} ${JSON.stringify(input)}`);
            }
}

try {
  // An earlier selected result is saved before the method lookup. Only
  // the second selection runs during construction of the argument.
  for (const opt of [0, 1, 2]) for (const tail of ['', ', make(2, obj.z)']) {
    const text = `export function run(obj, make, wrap) {
      const x = obj.x;
      const saved = make(0, x == null ? "" : x);
      const b = obj.b;
      obj.put(wrap([saved, make(1, b == null ? "" : b)${tail}]));
    }`;
    const label = `saved-selection-${opt}-${tail.length}`;
    const {published, output} = record(label, text, opt);
    assert.equal(published.source_status, 0, label);
    const original = await load(text);
    const actual = await load(readFileSync(join(output, published.source), 'utf8'));
    const observeCall = (run, x, b, fault) => {
      const events = [];
      const mark = (...event) => {
        events.push(event);
        if (events.length === fault) throw events;
      };
      const obj = {
        get x() { mark('x'); return x; },
        get b() { mark('b'); return b; },
        get z() { mark('z'); return 7; },
        get put() {
          mark('lookup');
          return function (values) { mark('call', this === obj, values); };
        },
      };
      try {
        run(obj, (i, v) => { mark('make', i, v); return v; },
          values => { mark('wrap', values); return values; });
        return ['ok', events];
      } catch (error) {
        if (error !== events) throw error;
        return ['throw', events];
      }
    };
    for (const x of [null, 0]) for (const b of [undefined, false]) {
      const count = observeCall(original, x, b, 0)[1].length;
      for (let fault = 0; fault <= count; ++fault)
        assert.deepEqual(observeCall(actual, x, b, fault), observeCall(original, x, b, fault), label);
    }
  }
  // The selected argument seals the callee after the checked lookup has
  // already been composed. Both calls must keep their own reference.
  for (const opt of [0, 1, 2]) for (const construct of [false, true]) {
    const earlier = construct ? 'new Box(key)' : 'make(key)';
    const text = `let key = "seed";
      export function get() { return key; }
      export function run(obj, make, Box, ok, x, y) {
        const result = obj.put(${earlier}, x).put(${earlier}, ok ? x : y);
        if (!x) return result;
        try { return make(result); } catch (e) { return result; }
      }`;
    const label = `checked-callee-${opt}-${construct}`;
    const {published, output} = record(label, text, opt);
    assert.equal(published.source_status, 0, label);
    const original = await load(text);
    const actual = await load(readFileSync(join(output, published.source), 'utf8'));
    const invoke = (run, ok, fault) => {
      const events = [];
      const mark = value => {
        events.push(value);
        if (events.length === fault) throw events;
      };
      const receiver = id => ({
        get put() {
          mark(['lookup', id]);
          const owner = this;
          return function (key, item) {
            assert.equal(this, owner);
            mark(['call', id, key, item]);
            return id ? item : receiver(1);
          };
        },
      });
      function make(value) {
        mark([new.target ? 'construct' : 'make', value]);
        return {value};
      }
      try { return [run(receiver(0), make, make, ok, 3, 7), events]; }
      catch (error) { assert.equal(error, events); return events; }
    };
    for (const ok of [false, true]) for (let fault = 0; fault <= 7; ++fault)
      assert.deepEqual(invoke(actual, ok, fault), invoke(original, ok, fault), label);
  }
  const variants = [
    ['inverted-return', 'function', `return target.send(${argument});`],
    ['inverted-await', 'async function', `return await target.send(${argument});`],
    ['inverted-loop', 'function', `for (const value of values) { target.send(${argument}); } return target;`],
  ];
  for (const [name, prefix, body] of variants) {
    const source = sourceFor(prefix, body);
    const {published, output} = record(name, source, 2);
    await compare(published, output, source, name);
  }
  // O0 can forward the optional-chain Phi directly to another Phi. This
  // differs from an arm expression with an exact Phi-input producer. Keep
  // the refusal until the distinct forwarding proof can produce equivalent
  // source, at which point this same oracle checks that source.
  const source = sourceFor('function', 'return target.send(value.enabled ? value.attrs?.kind : "");');
  const {published, output} = record('direct-phi', source, 0);
  if (published.source_status === 0) await compare(published, output, source, 'direct-phi');
  else {
    assert.equal(published.source_status, 3);
    assert.ok(published.source_failure.causes.some(
      cause => cause.domain === 'abcd::source::CallReferenceError' && cause.value === 1));
  }
} finally {
  rmSync(directory, {recursive: true, force: true});
}
