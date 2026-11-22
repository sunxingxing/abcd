import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, compiler] = process.argv.slice(2);
const root = mkdtempSync(join(tmpdir(), 'abcd-literal-field-values-'));
const cases = {
  array: 'return await receiver.consume([await first(), await next() ?? 0]);',
  promiseAll: 'return await Promise.all([await first(), await next() ?? 0]);',
  catchArray: 'try { return await receiver.consume([await first(), await next() ?? 0]); } catch (error) { return receiver.fail(error); }',
  spread: 'return await receiver.consume({first: await first(), ...(await next() ?? {})});',
  siblings: 'return await receiver.consume([await first(), await next() ?? 0, await first() || 1, (await next())?.value]);',
};

async function observe(run, selected, fault) {
  const trace = [];
  const failure = new Error('sentinel');
  const marker = {};
  const event = (name, value) => {
    trace.push(name);
    if (name === fault) throw failure;
    return value;
  };
  const object = {get value() { return event('get value', marker); }};
  const first = () => {
    event('first call');
    return Promise.resolve().then(() => event('first settle', marker));
  };
  const next = () => {
    event('next call');
    return Promise.resolve().then(() => event('next settle', selected === 'object' ? object : selected));
  };
  function describe(value) {
    if (value === marker) return '<marker>';
    if (value === object) return '<input object>';
    if (Array.isArray(value)) return value.map(describe);
    if (value !== null && typeof value === 'object')
      return Object.entries(value).map(([key, item]) => [key, describe(item)]);
    return value;
  }
  const receiver = {
    get consume() { return event('get consume', function (value) {
      trace.push(['consume', this === receiver, describe(value)]);
      return Promise.resolve().then(() => event('consume settle', value));
    }); },
    fail(error) { trace.push(['catch', this === receiver, error === failure]); return 'caught'; },
  };
  try { trace.push(['result', describe(await run(receiver, first, next))]); }
  catch (error) { trace.push(['throw', error.name, error === failure]); }
  return trace;
}

try {
  let checked = 0;
  for (const [name, body] of Object.entries(cases)) {
    const source = `export async function run(receiver, first, next) { ${body} }`;
    const expected = (await import('data:text/javascript,' + encodeURIComponent(source))).run;
    const input = join(root, name + '.js');
    writeFileSync(input, source);
    for (const optimization of [0, 2]) {
      const output = join(root, `${name}-O${optimization}`);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--target-api-version=12',
        `--opt-level=${optimization}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--value-source']);
      const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = manifest.records.find(item => item.source_status !== 2);
      assert.ok(record?.source_complete, JSON.stringify(record?.source_failure));
      const observed = (await import(pathToFileURL(join(output, record.source)))).run;
      for (const selected of [undefined, null, false, 0, '', 'object'])
        for (const fault of [null, 'get consume', 'first call', 'first settle', 'next call', 'next settle', 'get value', 'consume settle']) {
          assert.deepEqual(await observe(observed, selected, fault), await observe(expected, selected, fault),
            `${name}/O${optimization}/${String(selected)}/${fault}`);
          checked++;
        }
    }
  }
  console.log(JSON.stringify({cases: checked}));
} finally {
  rmSync(root, {recursive: true, force: true});
}
