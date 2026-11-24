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
    for (const api of [12, 18]) for (const opt of [0, 2]) {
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
      // The pinned compiler requires an identifier for this export alias.
      const roundtrip = prefix + '-roundtrip.js';
      writeFileSync(roundtrip, output.replace('export { probe as "probe" };', 'export { probe };'));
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
  console.log(JSON.stringify({comparisons}));
} finally {
  rmSync(root, {recursive: true, force: true});
}
