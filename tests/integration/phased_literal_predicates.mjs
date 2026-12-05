import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const [engine, compiler] = process.argv.slice(2);
const work = mkdtempSync(join(process.cwd(), 'abcd-phased-literal-predicates-'));
const fixtures = [
  ['nested_object', 'receiver?.a?.set', '{data: {items: []}}'],
  ['nested_array', 'receiver.set', '[{data: {items: []}}]'],
  ['field_effect', 'receiver.set', '{data: {items: mark()}}'],
  ['retained_argument', 'receiver?.a?.set', 'input'],
];
const load = async source => (await import(`data:text/javascript,${encodeURIComponent(source)}`)).run;

async function observe(run, absent, fault, replace) {
  const events = [];
  const token = {};
  const event = (label, value) => {
    events.push(label);
    if (label === fault) throw token;
    return value;
  };
  const set = target => function (value) {
    assert.equal(this, target);
    return event('set', value);
  };
  const child = {get set() { return event('get set', set(child)); }};
  const receiver = {
    get a() { return event('receiver.a', absent === 'receiver.a' ? null : child); },
    get set() { return event('get set', set(receiver)); },
  };
  const result = {
    get get() {
      return event('get result.get', function () {
        assert.equal(this, result);
        return event('result.get', 17);
      });
    },
  };
  const builder = {
    get build() {
      return event('get build', function (input) {
        assert.equal(this, builder);
        event(`build ${JSON.stringify(input)}`);
        return {
          get result() { return event('build.result', absent === 'result' ? undefined : result); },
        };
      });
    },
  };
  const maker = {
    get make() {
      return event('get make', function () {
        assert.equal(this, maker);
        return event('make', builder);
      });
    },
  };
  const data = absent === 'data' ? null : {
    get a() {
      if (replace) for (const target of [child, receiver]) {
        Object.defineProperty(target, 'set', {value: () => event('replacement set', -1)});
      }
      return event('data.a', absent === 'data.a' ? undefined : maker);
    },
  };
  const mark = () => {
    if (replace) Object.defineProperty(builder, 'build', {value: () => event('replacement build', {})});
    return event('mark', ['marked']);
  };
  const value = await run(absent === 'receiver' ? undefined : receiver, data, 29, mark, {data: {items: []}});
  if (value === token) return {events, error: 'original exception'};
  if (value instanceof Error) return {events, error: value.name};
  return {events, value};
}

let comparisons = 0;
try {
  for (const [name, callee, literal] of fixtures) {
    const source = `export async function run(receiver, data, fallback, mark, input) {
      try { return ${callee}(Boolean(data?.a?.make().build(${literal}).result?.get()) || fallback); }
      catch (error) { return error; }
    }`;
    const file = join(work, name + '.js');
    writeFileSync(file, source);
    const original = await load(source);
    for (const opt of [0, 2]) {
      const output = join(work, `${name}-O${opt}`);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=17',
        `--record-name=${name}`, `--opt-level=${opt}`, `--output=${abc}`, file]);
      execFileSync(engine, [abc, output, '--value-source', '--debug-artifacts', '--workers', '8']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      assert.equal(record?.source_complete, true, `${name}/O${opt}: ${JSON.stringify(record?.source_failure)}`);
      const recovered = await load(readFileSync(join(output, record.source), 'utf8'));
      for (const absent of [null, 'receiver', 'receiver.a', 'data', 'data.a', 'result']) {
        for (const replace of [false, true]) {
          const control = await observe(original, absent, undefined, replace);
          assert.ok(control.events.every(label => !label.startsWith('replacement')));
          if (absent === 'data' || absent === 'data.a') {
            assert.equal(control.value, 29);
            assert.ok(!control.events.includes('get build'));
          }
          if ((absent === 'receiver' || absent === 'receiver.a') && callee.startsWith('receiver?.')) {
            assert.equal(control.value, undefined);
            assert.ok(!control.events.includes('data.a'));
          }
          for (const fault of [undefined, ...new Set(control.events)]) {
            assert.deepEqual(await observe(recovered, absent, fault, replace),
              await observe(original, absent, fault, replace), `${name}/O${opt}/${absent}/${replace}/${fault}`);
            ++comparisons;
          }
        }
      }
    }
  }
  console.log(`Phased literal predicates: ${comparisons} behavioral comparisons`);
} finally {
  rmSync(work, {recursive: true, force: true});
}
