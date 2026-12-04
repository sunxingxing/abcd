import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const [engine, compiler, build] = process.argv.slice(2);
const directory = mkdtempSync(join(build, 'shared-argument-immediates-'));
const variants = [
  ['siblings', 'function', 'const code = getCode();',
    'target.send(id, code === 0, code === 0 ? undefined : code)'],
  ['earlier-effect', 'function', 'const code = getCode();',
    'target.send(first(id), code === 0, code === 0 ? undefined : code)'],
  ['suspension', 'async function', 'const code = await getCode();',
    'target.send(id, code === 0, code === 0 ? undefined : code)'],
  ['coercion', 'function', 'const code = getCode();',
    'target.send(id, code == 0, code == 0 ? undefined : code)'],
  ['different-constants', 'function', 'const code = getCode();',
    'target.send(id, code === 0, code === 1 ? undefined : code)'],
  ['observable-value', 'function', 'const code = getCode(), threshold = target.threshold;',
    'target.send(id, code == threshold, code == threshold ? undefined : code)'],
];
const sourceFor = (prefix, before, call) =>
  `export ${prefix} run(target, id, getCode, observe, first) { try { ${before} return ${call}; } catch (e) { return observe(e); } }`;
const load = async text =>
  (await import(`data:text/javascript;base64,${Buffer.from(text).toString('base64')}`)).run;

async function observe(run, codeShape, fail, replace) {
  const events = [], marker = {};
  const signal = name => {
    events.push(name);
    if (name === fail) throw marker;
  };
  let coercions = 0;
  const code = Array.isArray(codeShape) ? {
    valueOf() {
      signal(`coerce ${++coercions}`);
      return codeShape[coercions - 1];
    },
  } : codeShape;
  const target = {
    get send() {
      signal('callee');
      return function (id, boolean, result) {
        assert.equal(this, target);
        signal('invoke');
        return [id, boolean, result === code && Array.isArray(codeShape) ? 'original object' : result];
      };
    },
    get threshold() {
      signal('threshold');
      return 0;
    },
  };
  const result = await run(target, 'identifier',
    () => { signal('code'); return code; },
    error => {
      assert.equal(error, marker);
      signal('catch');
      return fail;
    },
    id => {
      signal('first argument');
      if (replace) Object.defineProperty(target, 'send', {
        configurable: true,
        value() { assert.fail('member read repeated after the first argument'); },
      });
      return id;
    });
  return {events, result};
}

try {
  for (const [name, prefix, before, call] of variants) {
    const source = sourceFor(prefix, before, call);
    const sourcePath = join(directory, `${name}.js`);
    writeFileSync(sourcePath, source);
    const original = await load(source);
    for (const opt of [0, 2]) {
      const abc = join(directory, `${name}-O${opt}.abc`);
      const output = join(directory, `${name}-O${opt}`);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=24',
        `--record-name=${name}`, `--source-file=${name}.js`, `--opt-level=${opt}`, `--output=${abc}`, sourcePath]);
      execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      assert.equal(record.source_status, 0, `${name} O${opt} ${JSON.stringify(record.source_failure)}`);
      const recovered = await load(readFileSync(join(output, record.source), 'utf8'));
      for (const shape of [0, 1, null, '0', [0, 1], [1, 0]])
        for (const fail of ['', 'code', 'threshold', 'callee', 'first argument', 'coerce 1', 'coerce 2', 'invoke'])
          for (const replace of [false, true])
            assert.deepEqual(await observe(recovered, shape, fail, replace),
              await observe(original, shape, fail, replace),
              `${name} O${opt} ${JSON.stringify([shape, fail, replace])}`);
    }
  }
} finally {
  rmSync(directory, {recursive: true, force: true});
}
