import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, compiler] = process.argv.slice(2);
const directory = mkdtempSync(join(tmpdir(), 'abcd-nested-call-reference-'));
const inner = 'nested: {mode: cfg.kind === mode ? cfg.mode : cfg.fallback, tail: cfg.tail}';
const fieldTests = 'cfg.is(mode, null) || cfg.is(mode, (cfg.discard, undefined))';
const guardedField = `mode: (${fieldTests})
  ? cfg.mode : cfg.fallback`;
const argumentsByShape = {
  nested: `{url: cfg.url, ${inner}, final: cfg.end}`,
  siblings: `{url: cfg.url, ${inner}, second: {size: cfg.vertical ? cfg.big : cfg.small}, final: cfg.end}`,
  callbacks: `{
    url: cfg.url,
    nested: {mode: cfg.kind === mode ? cfg.mode : cfg.fallback, assets: saved,
      hit: x => cfg.hit(x), tail: cfg.tail}
  }`,
  nativeChild: `{
    url: cfg.url, nested: {mode: cfg.kind, data: [2, 3]},
    final: cfg.optional()?.(value => cfg.hit(value))
  }`,
  direct: '{url: cfg.url, mode: cfg.kind === mode ? cfg.mode : cfg.fallback, tail: cfg.tail}',
  discardedPredicate: `{url: cfg.url, ${guardedField}, tail: cfg.tail}`,
  discardedComputed: `{url: cfg.url, ${guardedField}, tail: cfg.tail}, cfg.trailing()`,
  discardedArm: `{url: cfg.url, mode: (${fieldTests} || cfg.is(mode, (cfg.discard, false)))
    ? (cfg.discard, undefined) : cfg.fallback, tail: cfg.tail}`,
};

async function observe(run, mode, fault) {
  const events = [];
  const marker = new Error(fault);
  const event = (name, result) => {
    events.push(name);
    if (name === fault) throw marker;
    return result;
  };
  const target = {
    get load() {
      return event('lookup', function (options) {
        assert.equal(this, target);
        event('invoke');
        const result = {...options};
        if (options.nested?.hit) result.nested = {...options.nested, hit: options.nested.hit(5)};
        return fault === 'reject' ? Promise.reject(marker) : Promise.resolve(result);
      });
    },
    error(error) {
      assert.equal(this, target);
      events.push(['catch', error === marker]);
      return error;
    },
  };
  const cfg = {
    get url() {
      Object.defineProperty(target, 'load', {value() { throw new Error('looked up twice'); }});
      return event('url', 'value');
    },
    get kind() { return event('kind', 1); },
    get mode() { return event('mode', 'resolved'); },
    get fallback() { return event('fallback', 'fallback'); },
    get tail() { return event('tail', 2); },
    get vertical() { return event('vertical', mode === 1); },
    get big() { return event('big', 3); },
    get small() { return event('small', 4); },
    get end() { return event('end', 9); },
    get request() { return event('request', 'load'); },
    get discard() { return event('discard'); },
    key(value) { assert.equal(this, cfg); return event('key', value); },
    is(value, hint) {
      assert.equal(this, cfg);
      if (hint === false) return event('third predicate', value === 2);
      return event(hint === null ? 'first predicate' : 'second predicate',
        hint === null ? value === 0 : value === 1);
    },
    trailing() { assert.equal(this, cfg); return event('trailing', false); },
    get optional() {
      return event('optional', () => mode === 1 ? callback => event('register', callback(6)) : undefined);
    },
    prepare() { assert.equal(this, cfg); return event('prepare', 'assets'); },
    hit(value) { assert.equal(this, cfg); return event('hit', value + 10); },
  };
  try {
    const value = await run(target, cfg, mode);
    return {events, value: value === marker ? 'original error' : value};
  } catch (error) {
    assert.equal(error, marker);
    return {events, thrown: 'original error'};
  }
}

try {
  let comparisons = 0;
  for (const [name, argument] of Object.entries(argumentsByShape)) {
    const awaited = name !== 'nativeChild';
    const discarded = name.startsWith('discarded');
    const member = name === 'discardedComputed' ? 'target[cfg.key(cfg.request)]' : 'target.load';
    const source = `export ${awaited ? 'async ' : ''}function run(target, cfg, mode) {
      try {
        ${name === 'callbacks' ? 'const saved = cfg.prepare();' : ''}
        return ${awaited ? 'await ' : ''}${member}(${argument});
      } catch (error) { return target.error(error); }
    }`;
    const input = join(directory, `${name}.js`);
    writeFileSync(input, source);
    const original = (await import(`data:text/javascript,${encodeURIComponent(source)}`)).run;
    for (const api of [12, 24]) for (const level of [0, 2]) {
      const label = `${name}-API${api}-O${level}`;
      const output = join(directory, label);
      const abc = `${output}.abc`;
      execFileSync(compiler, ['--module', '--merge-abc', `--target-api-version=${api}`,
        `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--debug-artifacts']);
      const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const row = manifest.records.find(entry => entry.source_status !== 2);
      assert.ok(row?.source_complete, `${label} ${JSON.stringify(row?.source_failure)}`);
      const recovered = (await import(pathToFileURL(join(output, row.source)))).run;
      const faults = discarded
        ? ['', 'request', 'key', 'lookup', 'url', 'first predicate', 'discard',
          'second predicate', 'third predicate', 'mode', 'fallback', 'tail', 'trailing', 'invoke', 'reject']
        : ['', 'lookup', 'url', 'kind', 'mode', 'fallback', 'tail', 'vertical', 'big',
          'small', 'end', 'prepare', 'optional', 'register', 'hit', 'invoke', 'reject'];
      for (const mode of discarded ? [0, 1, 2, 3] : [0, 1]) for (const fault of faults) {
        assert.deepEqual(await observe(recovered, mode, fault), await observe(original, mode, fault),
          `${label} ${mode} ${fault}`);
        comparisons++;
      }
    }
  }
  console.log(`Nested literal call reference: ${comparisons} behavior comparisons passed`);
} finally {
  rmSync(directory, {recursive: true, force: true});
}
