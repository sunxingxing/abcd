import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [structure, compiler] = process.argv.slice(2);
const directory = mkdtempSync(join(tmpdir(), 'abcd-class-static-try-'));
const fixtures = [
  {name: 'closed', argument: '', handler: 'error'},
  {name: 'class-inner', argument: 'C', handler: 'C, error'},
  {name: 'capturing-closure', argument: '() => C', handler: 'C, error'},
  {name: 'field-and-catch', argument: '() => C', handler: 'C, error', fields: true},
];
const marker = {};
const replacement = {};

async function observe(url, fixture, outcome) {
  const trace = [];
  let initialized;
  globalThis.beforeField = () => {
    trace.push('before');
    if (outcome === 'field-error') throw marker;
    return 1;
  };
  globalThis.afterField = () => {
    trace.push('after');
    return 2;
  };
  globalThis.onInit = (...args) => {
    trace.push('init');
    if (fixture.argument === '() => C') initialized = args[0]();
    else if (fixture.argument) initialized = args[0];
    else assert.equal(args.length, 0);
    if (fixture.fields) {
      assert.equal(initialized.before, 1);
      assert.equal(Object.hasOwn(initialized, 'after'), false);
    }
    if (outcome !== 'normal') throw marker;
  };
  globalThis.onError = (...args) => {
    trace.push('handler');
    if (fixture.argument) assert.equal(args.shift(), initialized);
    assert.deepEqual(args, [marker]);
    if (outcome === 'rethrow') throw replacement;
  };
  try {
    if (outcome === 'field-error') {
      await assert.rejects(import(url), error => error === marker);
      assert.deepEqual(trace, ['before']);
      return;
    }
    if (outcome === 'rethrow') {
      await assert.rejects(import(url), error => error === replacement);
    } else {
      const {C, complete} = await import(url);
      assert.equal(complete, C);
      if (fixture.argument) assert.equal(C, initialized);
      if (fixture.fields) assert.equal(C.after, 2);
    }
    const expected = fixture.fields ? ['before'] : [];
    expected.push('init');
    if (outcome !== 'normal') expected.push('handler');
    if (outcome !== 'rethrow' && fixture.fields) expected.push('after');
    assert.deepEqual(trace, expected);
  } finally {
    delete globalThis.beforeField;
    delete globalThis.afterField;
    delete globalThis.onInit;
    delete globalThis.onError;
  }
}

let cases = 0;
try {
  for (const fixture of fixtures) {
    const input = join(directory, fixture.name + '.js');
    const source = `export class C {
      ${fixture.fields ? 'static before = globalThis.beforeField();' : ''}
      static {
        try { globalThis.onInit(${fixture.argument}); }
        catch (error) { globalThis.onError(${fixture.handler}); }
      }
      ${fixture.fields ? 'static after = globalThis.afterField();' : ''}
    }
    export const complete = C;`;
    writeFileSync(input, source);
    for (const opt of [0, 2]) {
      const out = join(directory, `${fixture.name}-O${opt}`);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=18',
        `--opt-level=${opt}`, `--output=${out}.abc`, input]);
      execFileSync(structure, [out + '.abc', out, '--value-source']);
      const manifest = JSON.parse(readFileSync(join(out, 'manifest.json'), 'utf8'));
      const [record] = manifest.records.filter(entry => entry.source_status !== 2);
      assert.equal(record.source_complete, true, JSON.stringify(record));
      for (const outcome of ['normal', 'caught', 'rethrow', ...(fixture.fields ? ['field-error'] : [])]) {
        const tag = `#O${opt}-${outcome}`;
        await observe(`data:text/javascript,${encodeURIComponent(source)}${tag}`, fixture, outcome);
        await observe(pathToFileURL(join(out, record.source)).href + tag, fixture, outcome);
        cases++;
      }
    }
  }
} finally {
  rmSync(directory, {recursive: true, force: true});
}
console.log(`${cases} static initializer behavior comparisons`);
