// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const [engine, compiler] = process.argv.slice(2);
const fixtures = {
  caught: 'function run(o, defaults, consume) { try { const {a = 4, ...rest} = o; return consume(rest, a); } catch (e) { return ["caught"]; } }',
  caughtAlias: 'function run(o, defaults, consume) { try { const {b: n = false, ...rest} = o; return consume(n, rest); } catch (e) { return ["caught"]; } }',
  unusedFirst: 'function run(o, defaults) { const {a, b = defaults.value, ...rest} = o; return [b, rest]; }',
  unusedLast: 'function run(o, defaults) { const {a = defaults.value, b, ...rest} = o; return [a, rest]; }',
  unusedWithCapture: 'function run(o, defaults) { const {a, b = defaults.value, c, ...rest} = o; return [b, () => c, () => rest]; }',
  independentRead: 'function run(o, defaults) { o.a; const {a, b = defaults.value, ...rest} = o; return [b, rest]; }',
  last: 'function run(o, defaults) { const {a, b = defaults.value, ...rest} = o; return [a, b, rest]; }',
  computedAfterDefault: "function run(o, defaults) { const {a = defaults.value, ['b']: b, ...rest} = o; return [a, b, rest]; }",
  computedWithDefault: "function run(o, defaults) { const {a = defaults.value, ['b']: b = defaults.value, ...rest} = o; return [a, b, rest]; }",
  middle: 'function run(o, defaults) { const {a = defaults.value, b, ...rest} = o; return [a, b, rest]; }',
  both: 'function run(o, defaults) { const {a = defaults.value, b = defaults.value, ...rest} = o; return [a, b, rest]; }',
  async: 'async function run(o, defaults, consume) { const {a, b = defaults.value, ...rest} = o; return await consume(a, b, rest); }',
  plain: 'function run(o) { const {a, b, ...rest} = o; return [a, b, rest]; }',
  capturedFirst: 'function run(o, defaults) { const {a = defaults.value, b = false, c = 0, d = {}, ...rest} = o; return [() => a, b, c, d, rest]; }',
  capturedMiddle: 'function run(o, defaults) { const {a = false, b = defaults.value, c = 0, d = {}, ...rest} = o; return [a, () => b, c, d, rest]; }',
  capturedLast: 'function run(o, defaults) { const {a = false, b = defaults.value, c = 0, d = {}, ...rest} = o; return [a, b, c, () => d, rest]; }',
  capturedSeveral: 'function run(o, defaults) { const {a = false, b = defaults.value, c = 0, d = {}, ...rest} = o; return [a, () => b, () => c, d, () => rest]; }',
  observedDuringGet: 'function run(o, defaults, register) { const read = () => b; register(read); var {a = false, b = defaults.value, c = 0, d = {}, ...rest} = o; return [a, read, c, d, rest]; }',
};

const work = mkdtempSync(join(process.cwd(), 'abcd-object-rest-default-'));
const load = async text => (await import('data:text/javascript,' + encodeURIComponent(text))).run;

async function observe(run, a, b, failure) {
  const trace = [];
  const thrown = {};
  let capture;
  const event = (name, value) => {
    trace.push(name);
    if (name === failure) throw thrown;
    return value;
  };
  const input = {
    get a() { return event('a', a); },
    get b() { return event('b', b); },
    get c() {
      if (capture) trace.push(['captured at c', capture()]);
      return event('c', 9);
    },
    get d() { return event('d', undefined); },
    get tail() {
      if (capture) trace.push(['captured at tail', capture()]);
      return event('tail', 12);
    },
  };
  Object.defineProperty(input, 'hidden', {value: 1});
  const defaults = {get value() {
    event('default');
    Object.defineProperty(input, 'd', {value: 23, enumerable: true, configurable: true});
    return 44;
  }};
  try {
    const returned = await run(input, defaults, (...values) => {
      if (values.length === 1 && typeof values[0] === 'function') {
        capture = values[0];
        return;
      }
      return event('consume', values);
    });
    return {trace, returned: returned.map(value => typeof value === 'function' ? value() : value)};
  } catch (error) {
    assert.equal(error, thrown);
    return {trace, threw: true};
  }
}

async function checkRestThenArgument() {
  const defaultedRepeated = 'const {deeplink: picked = part.fallback(), ...rest} = metadata;';
  const patterns = {
    separate: 'const {id: picked, ...rest} = metadata;',
    repeated: 'const {deeplink: picked, ...rest} = metadata;',
    empty: 'const {...rest} = metadata; const picked = undefined;',
    defaulted: 'const {id: picked = part.fallback(), ...rest} = metadata;',
    defaultedRepeated,
    loop: defaultedRepeated,
  };
  async function observeCall(run, absent, id, failure) {
    const trace = [], marker = {};
    const at = (site, value) => {
      trace.push(site);
      if (site === failure) throw marker;
      return value;
    };
    let reads = 0, observed;
    const metadata = absent ? null : {
      get id() { return at('id', id); },
      get deeplink() {
        ++reads;
        return at('deeplink ' + reads, reads === 1 && id === undefined ? undefined : {
          [Symbol.toPrimitive]() { return at('coercion', 'open'); },
        });
      },
      get tail() { return at('tail', 4); },
    };
    const log = {get debug() {
      return at('member', function (...values) {
        assert.equal(this, log);
        return at('call', values);
      });
    }};
    const part = {
      observe(picked, rest) { observed = at('observe', JSON.stringify([picked, rest])); },
      get TAG() {
        if (failure === 'replace') Object.defineProperty(log, 'debug', {
          value() { return at('replacement'); },
        });
        return at('tag', 'audio');
      },
      async begin() { at('await'); },
      fallback() { return at('default', 7); },
      missing() { return at('missing', 'missing'); },
      handle(error) { assert.equal(error, marker); return at('catch', 'caught'); },
    };
    try {
      return {trace, value: await run(log, part, metadata), observed};
    } catch (error) {
      assert.equal(error, marker);
      return {trace, threw: true, observed};
    }
  }
  let count = 0;
  for (const [name, pattern] of Object.entries(patterns)) for (const awaited of [false, true]) {
    const label = `rest-argument-${name}-${awaited ? 'await' : 'normal'}`;
    const call = 'log.debug(part.TAG, "uri: " + metadata?.deeplink + "")';
    const invocation = name === 'loop' ? `result = ${call};` : `return ${call};`;
    const visit = `${pattern} part.observe(picked, rest); ` +
      (awaited ? `try { await part.begin(); ${invocation} } catch (error) { return part.handle(error); }` : invocation);
    const body = name === 'loop' ? `let result; for (let i = 0; i < 2; ++i) { ${visit} } return result;` : visit;
    const text = `export ${awaited ? 'async ' : ''}function run(log, part, metadata) {
      if (metadata == null) return part.missing();
      ${body}
    }`;
    const original = await load(text);
    const input = join(work, label + '.js');
    writeFileSync(input, text);
    for (const opt of [0, 1, 2]) {
      const out = join(work, `${label}-O${opt}`);
      const abc = out + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=24',
        `--opt-level=${opt}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, out, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(out, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      assert.ok(record?.source_complete, JSON.stringify({label, opt, record}));
      const recovered = await load(readFileSync(join(out, record.source), 'utf8'));
      for (const [absent, id] of [[true, undefined], [false, undefined], [false, 3]])
        for (const fault of ['', 'missing', 'id', 'deeplink 1', 'deeplink 2', 'tail', 'default',
          'observe', 'await', 'member', 'tag', 'coercion', 'call', 'replace']) {
          const expected = await observeCall(original, absent, id, fault);
          if (fault === 'replace') {
            const replaced = name === 'loop' && !absent;
            assert.equal(expected.trace.includes('replacement'), replaced);
            if (replaced) assert.ok(expected.trace.indexOf('call') < expected.trace.indexOf('replacement'));
          }
          assert.deepEqual(await observeCall(recovered, absent, id, fault), expected, `${label}/${fault}`);
          ++count;
        }
    }
  }
  console.log(`${count} member argument comparisons after object rest`);
}

let comparisons = 0;
try {
  await checkRestThenArgument();
  for (const [name, definition] of Object.entries(fixtures)) {
    const text = 'export ' + definition;
    const original = await load(text);
    if (name === 'observedDuringGet') {
      const result = await observe(original, undefined, undefined, 'c');
      assert.deepEqual(result, {trace: ['a', 'b', 'default', ['captured at c', 44], 'c'], threw: true});
    }
    const input = join(work, name + '.js');
    writeFileSync(input, text);
    for (const opt of [0, 1, 2]) {
      const out = join(work, `${name}-O${opt}`);
      const abc = out + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=17',
        `--record-name=${name}`, `--opt-level=${opt}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, out, '--workers', '8', '--value-source', '--language-source', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(out, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      assert.ok(record?.source_complete, JSON.stringify({name, opt, record}));
      const recovered = await load(readFileSync(join(out, record.source), 'utf8'));
      for (const a of [undefined, null, 0, 8]) for (const b of [undefined, false, '', 7]) {
        for (const failure of ['', 'a', 'b', 'default', 'c', 'd', 'tail', 'consume']) {
          assert.deepEqual(await observe(recovered, a, b, failure), await observe(original, a, b, failure),
            JSON.stringify({name, opt, a, b, failure}));
          ++comparisons;
        }
      }
    }
  }
  // The same handler observes different values before the first Get and
  // during the rest copy. A single snapshot cannot represent both throws.
  const staged = `export function run(o, get) {
    let x = 7, r;
    try { ({a: x = 4, ...r} = o); return get(x, r); } catch (e) { return x; }
  }`;
  const original = await load(staged);
  assert.equal(original({get a() { throw 1; }}), 7);
  assert.equal(original({get tail() { throw 1; }}), 4);
  const input = join(work, 'staged.js');
  writeFileSync(input, staged);
  for (const opt of [0, 1, 2]) {
    const out = join(work, 'staged-O' + opt);
    const abc = out + '.abc';
    execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=18',
      `--opt-level=${opt}`, `--output=${abc}`, input]);
    execFileSync(engine, [abc, out, '--workers', '8', '--debug-artifacts']);
    const {records} = JSON.parse(readFileSync(join(out, 'manifest.json')));
    const record = records.find(row => row.source_status !== 2);
    assert.equal(record.source_status, 3);
    assert.equal(record.source, undefined);
    assert.deepEqual(record.source_failure.causes[0], {domain: 'abcd::source::EvaluationError', value: 5});
  }
  console.log(`${comparisons} object rest default behavior comparisons`);
} finally {
  rmSync(work, {recursive: true, force: true});
}
