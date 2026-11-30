import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';

const [engine, compiler] = process.argv.slice(2);
const variants = {
  named: '{id: host.id, params: []}.id',
  computed: '{id: host.id, params: []}[host.key()]',
  binary: '{id: host.id, params: []}.id + host.extra',
  nestedArray: '[{id: host.id, params: []}, []][0].id',
  scalar: 'host.id',
};

let moduleLoad = 0;
async function observe(text, earlyFailure, lateFailure) {
  const events = [];
  const sentinel = {};
  const context = {};
  let failure = earlyFailure;
  const log = name => {
    events.push(name);
    if (name === failure) throw sentinel;
  };
  const resource = {
    get finish() {
      log('finish getter');
      return function(value) {
        assert.equal(this, resource);
        log('finish call');
        return value * 2;
      };
    },
  };
  const response = {get resource() { log('resource getter'); return resource; }};
  const host = {
    get factory() {
      log('factory getter');
      return function(input, value) {
        assert.equal(this, host);
        assert.equal(input, context);
        assert.equal(value, 42);
        log('factory call');
        return {get then() {
          log('then getter');
          return (resolve, reject) => {
            log('then call');
            if (failure === 'reject') reject(sentinel);
            else resolve(response);
          };
        }};
      };
    },
    get id() { log('id getter'); return 5; },
    key() { assert.equal(this, host); log('key call'); return 'id'; },
    get extra() { log('extra getter'); return {[Symbol.toPrimitive]() { log('coerce'); return 7; }}; },
    caught(error) {
      assert.equal(this, host);
      assert.ok(error === sentinel || error instanceof ReferenceError);
      log(error === sentinel ? 'caught sentinel' : 'caught TDZ');
      return error === sentinel ? 'sentinel' : 'TDZ';
    },
  };
  globalThis.abcHarness = {host, context};
  try {
    const module = await import('data:text/javascript;base64,' + Buffer.from(text).toString('base64') + '#' + moduleLoad++);
    const early = await module.early;
    assert.deepEqual(events, ['factory getter', earlyFailure ? 'caught sentinel' : 'caught TDZ']);
    failure = lateFailure;
    return {early, late: await module.run(host, context), events};
  } finally {
    delete globalThis.abcHarness;
  }
}

const root = mkdtempSync(join(tmpdir(), 'abcd-checked-literal-operands-'));
let cases = 0;
try {
  for (const [name, argument] of Object.entries(variants)) {
    const source = `export async function run(host, context) {
      try { return (await host.factory(context, value)).resource.finish(${argument}); }
      catch (error) { return host.caught(error); }
    }
    export const early = run(globalThis.abcHarness.host, globalThis.abcHarness.context);
    let value = 42;`;
    const input = join(root, name + '.js');
    writeFileSync(input, source);
    for (const api of [13, 18, 24]) for (const level of [0, 2]) {
      const output = join(root, `${name}-${api}-${level}`);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', `--target-api-version=${api}`,
        `--opt-level=${level}`, `--record-name=${name}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--debug-artifacts', '--workers', '1']);
      const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = manifest.records.find(row => row.source_status !== 2);
      assert.equal(record.source_status, 0, `${name}/${api}/O${level}: ${JSON.stringify(record.source_failure)}`);
      const recovered = readFileSync(join(output, record.source), 'utf8');
      for (const earlyFailure of [undefined, 'factory getter']) {
        for (const lateFailure of [undefined, 'factory getter', 'factory call', 'then getter', 'then call', 'reject',
          'resource getter', 'finish getter', 'id getter', 'key call', 'extra getter', 'coerce', 'finish call']) {
          assert.deepEqual(await observe(recovered, earlyFailure, lateFailure), await observe(source, earlyFailure, lateFailure),
            `${name}/${api}/O${level}: ${earlyFailure}, ${lateFailure}`);
          cases++;
        }
      }
    }
  }
  console.log(`${cases} comparisons cover literal operands, TDZ, Reference order and async catch dispatch`);
} finally {
  rmSync(root, {recursive: true, force: true});
}
