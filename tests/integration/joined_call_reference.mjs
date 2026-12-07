import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const [engine, compiler, build] = process.argv.slice(2);
const directory = mkdtempSync(join(build, 'joined-call-reference-'));
const load = async source =>
  (await import(`data:text/javascript;base64,${Buffer.from(source).toString('base64')}`)).run;
const shapes = [
  {name: 'named', expression: '(base?.run)()'},
  {name: 'computed', expression: '(base?.[input?.name])()'},
  {name: 'async', expression: '(await (base?.[input?.name])())?.result', async: true},
  {name: 'chain', expression: 'base?.[input?.name]()', chain: true},
];

async function observe(run, state, fault) {
  const trace = [];
  const observeEvent = (event, value) => {
    trace.push(event);
    if (event === fault) throw new Error(`failure: ${event}`);
    return value;
  };
  const input = {get name() { return observeEvent('key', 'run'); }};
  const receiver = {get run() {
    return observeEvent('getter', state === 'notCallable' ? 0 : function (...args) {
      assert.equal(this, receiver);
      return observeEvent('invoke', {result: args.length});
    });
  }};
  const base = state === 'null' ? null : state === 'undefined' ? undefined : receiver;
  const result = await run(base, input, () => observeEvent('argument', 17));
  return {result, trace};
}

function exportRecord(abc, name, host = false) {
  const output = join(directory, name);
  const options = ['--workers', '8', '--debug-artifacts'];
  if (host) options.push('--host-iterator-bindings', 'arkIterator', 'arkObject', 'arkCallReceiver');
  execFileSync(engine, [abc, output, ...options]);
  const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
  const record = records.find(row => row.source_status !== 2);
  assert.ok(record, name);
  return {record, output};
}

try {
  // This immutable harness binding stands for the exact host call primitive.
  Object.defineProperty(globalThis, 'arkCallReceiver', {value: Reflect.apply});
  for (const shape of shapes) {
    const source = `export ${shape.async ? 'async ' : ''}function run(base, input, arg) {
      try { return ${shape.expression}; }
      catch (error) { return error.name; }
    }`;
    const sourcePath = join(directory, `${shape.name}.js`);
    writeFileSync(sourcePath, source);
    const original = await load(source);
    for (const opt of [0, 2]) {
      const name = `${shape.name}-O${opt}`;
      const abc = join(directory, `${name}.abc`);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=24',
        `--opt-level=${opt}`, `--output=${abc}`, sourcePath]);
      const ordinary = exportRecord(abc, name);
      if (!shape.chain) {
        assert.equal(ordinary.record.source_status, 3, name);
        const evidence = ordinary.record.source_failure.call_reference;
        assert.equal(evidence?.kind, 3, `${name} ${JSON.stringify(ordinary.record.source_failure)}`);
        assert.ok(Number.isInteger(evidence.property), name);
      }
      const selected = shape.chain ? ordinary : exportRecord(abc, `${name}-host`, true);
      assert.equal(selected.record.source_status, 0, `${name} ${JSON.stringify(selected.record.source_failure)}`);
      const recovered = await load(readFileSync(join(selected.output, selected.record.source)));
      for (const state of ['null', 'undefined', 'receiver', 'notCallable']) {
        for (const fault of [null, 'key', 'getter', 'argument', 'invoke']) {
          assert.deepEqual(await observe(recovered, state, fault), await observe(original, state, fault),
            `${name} state=${state} fault=${fault}`);
        }
      }
      const absent = await observe(recovered, 'null', null);
      assert.deepEqual(absent, {result: shape.chain ? undefined : 'TypeError', trace: []}, name);
    }
  }
} finally {
  rmSync(directory, {recursive: true, force: true});
}
