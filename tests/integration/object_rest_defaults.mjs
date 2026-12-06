import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const [engine, compiler] = process.argv.slice(2);
const fixtures = {
  last: 'function run(o, defaults) { const {a, b = defaults.value, ...rest} = o; return [a, b, rest]; }',
  middle: 'function run(o, defaults) { const {a = defaults.value, b, ...rest} = o; return [a, b, rest]; }',
  both: 'function run(o, defaults) { const {a = defaults.value, b = defaults.value, ...rest} = o; return [a, b, rest]; }',
  async: 'async function run(o, defaults, consume) { const {a, b = defaults.value, ...rest} = o; return await consume(a, b, rest); }',
  plain: 'function run(o) { const {a, b, ...rest} = o; return [a, b, rest]; }',
};

const work = mkdtempSync(join(process.cwd(), 'abcd-object-rest-default-'));
const load = async text => (await import('data:text/javascript,' + encodeURIComponent(text))).run;

async function observe(run, a, b, failure) {
  const trace = [];
  const thrown = {};
  const event = (name, value) => {
    trace.push(name);
    if (name === failure) throw thrown;
    return value;
  };
  const input = {
    get a() { return event('a', a); },
    get b() { return event('b', b); },
    get c() { return event('c', 9); },
    get d() { return event('d', undefined); },
  };
  Object.defineProperty(input, 'hidden', {value: 1});
  const defaults = {get value() {
    event('default');
    Object.defineProperty(input, 'd', {value: 23, enumerable: true, configurable: true});
    return 44;
  }};
  try {
    const returned = await run(input, defaults, (...values) => event('consume', values));
    return {trace, returned};
  } catch (error) {
    assert.equal(error, thrown);
    return {trace, threw: true};
  }
}

let comparisons = 0;
try {
  for (const [name, definition] of Object.entries(fixtures)) {
    const text = 'export ' + definition;
    const original = await load(text);
    const input = join(work, name + '.js');
    writeFileSync(input, text);
    for (const opt of [0, 2]) {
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
        for (const failure of ['', 'a', 'b', 'default', 'c', 'd', 'consume']) {
          assert.deepEqual(await observe(recovered, a, b, failure), await observe(original, a, b, failure),
            JSON.stringify({name, opt, a, b, failure}));
          ++comparisons;
        }
      }
    }
  }
  console.log(`${comparisons} object rest default behavior comparisons`);
} finally {
  rmSync(work, {recursive: true, force: true});
}
