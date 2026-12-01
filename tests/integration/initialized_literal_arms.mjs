import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const [engine, compiler, build] = process.argv.slice(2);
const directory = mkdtempSync(join(build, 'initialized-literal-arms-'));
const declaration = 'let payload = 5; export function change(value) { payload = value; }';
const args = '(target, a, b, flag = false, fallback)';
const options = 'flag ? {mode: 10, payload} : {mode: 20, payload}';
const body = (expression, prefix = '') =>
  `{ try { return ${prefix}target.emit(a, b, ${expression}); } catch (error) { return fallback(error); } }`;
const cases = [
  {name: 'async_class', source: `${declaration} export class Handler { async prepare${args} ${body(options, 'await ')} }`},
  {name: 'sync_class', source: `${declaration} export class Handler { prepare${args} ${body(options)} }`},
  {name: 'async_function', source: `${declaration} export async function prepare${args} ${body(
    options.replace('mode: 20, payload', 'mode: 20, payload: alt'), 'await ')} const alt = 6;`},
  {name: 'closure_class', source: `export function make(seed) { let payload = seed();
    return class Handler { async prepare${args} ${body(options, 'await ')} }; }`},
  {name: 'captured_local', source: `export async function prepare${args} { let payload = b;
    const read = () => payload; try { return await target.emit(a, b, ${options}).then(read); }
    catch (error) { return fallback(error); } }`},
  {name: 'uninitialized', source: `export function make(sink, seed) {
    class Handler { async prepare${args} ${body(options, 'await ')} }
    sink(Handler); let payload = seed(); return Handler;
  }`, escapes: true},
  {name: 'foreign_effect', source: `${declaration} export async function prepare${args}
    ${body(options.replace('mode: 10', 'mode: (a(), 10)'), 'await ')}`, rejected: true},
];
const load = async source =>
  import(`data:text/javascript;base64,${Buffer.from(source).toString('base64')}`);

async function observe(module, flag, fault, escapes) {
  const trace = [];
  const marker = new Error('injected error');
  const first = () => trace.push('independent operand effect');
  const second = 41;
  if (module.change) module.change(5);
  const target = {
    get emit() {
      trace.push('read member');
      if (fault === 'read') throw marker;
      if (module.change) module.change(19);
      Object.defineProperty(target, 'emit', {value() {
        throw new Error('member read twice');
      }});
      return function (a, b, options) {
        trace.push(['invoke', this === target, a === first, b === second, options]);
        if (fault === 'call') throw marker;
        if (fault === 'await') return Promise.reject(marker);
        return options.mode;
      };
    },
  };
  const fallback = error => {
    trace.push(['fallback', error === marker ? 'marker' : error.name]);
    return 'caught';
  };
  let prepare = module.prepare;
  if (module.Handler) prepare = new module.Handler().prepare;
  if (module.make) {
    if (escapes) {
      let pending;
      module.make(Handler => { pending = new Handler().prepare(target, first, second, flag, fallback); },
        () => second);
      return {trace, result: await pending};
    }
    prepare = new (module.make(() => second))().prepare;
  }
  try {
    return {trace, result: await prepare(target, first, second, flag, fallback)};
  } catch (error) {
    return {trace, thrown: error === marker ? 'marker' : error.name};
  }
}

try {
  for (const {name, source, escapes, rejected} of cases) {
    const input = join(directory, `${name}.js`);
    writeFileSync(input, source);
    const original = await load(source);
    for (const opt of [0, 2]) {
      const output = join(directory, `${name}-O${opt}`);
      const abc = `${output}.abc`;
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=24',
        `--opt-level=${opt}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const executable = records.filter(row => row.source_status !== 2);
      assert.equal(executable.length, 1, `${name}-O${opt}`);
      const [record] = executable;
      assert.equal(record.source_status, rejected ? 3 : 0,
        `${name}-O${opt} ${JSON.stringify(record.source_failure)}`);
      if (rejected) {
        assert.equal(record.source_failure.call_reference.temporary, 4);
        const {trace} = await observe(original, true);
        assert.deepEqual(trace.slice(0, 2), ['read member', 'independent operand effect']);
        continue;
      }
      const recovered = await load(readFileSync(join(output, record.source)));
      for (const flag of [true, false, undefined]) {
        for (const fault of ['', 'read', 'call', ...(name === 'sync_class' ? [] : ['await'])]) {
          assert.deepEqual(await observe(recovered, flag, fault, escapes),
            await observe(original, flag, fault, escapes), `${name}-O${opt} ${flag} ${fault}`);
        }
      }
      if (escapes) assert.deepEqual((await observe(recovered, true, '', true)).trace,
        ['read member', ['fallback', 'ReferenceError']]);
    }
  }
} finally {
  rmSync(directory, {recursive: true, force: true});
}
