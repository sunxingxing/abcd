import assert from 'node:assert/strict';
import { execFileSync } from 'node:child_process';
import { mkdtempSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';

const [engine, compiler] = process.argv.slice(2);
const load = async text => (await import('data:text/javascript;base64,' + Buffer.from(text).toString('base64'))).collect;
const variants = {
  independentPhi: `
    const prior = input.flag ? input.left : input.right;
    return [input.a ?? "", prior ?? "", input.b ?? ""].join(",");`,
  twoArrays: `
    const first = input.flag ? input.left : input.right;
    const list = [input.a ?? "", first ?? "", input.b ?? ""];
    host.observe(list);
    const second = input.flag ? input.right : input.left;
    return [input.c ?? "", second ?? "", input.d ?? ""].join(",");`,
  priorSelection: `
    const prior = (input.flag ? input.left : input.right) ?? "";
    return [input.a ?? "", prior, input.b ?? ""].join(",");`,
};

function observe(collect, flag, left, failure, hostile) {
  let trace = '', exposed, setterHits = 0;
  const token = {};
  const event = name => {
    trace += name + ';';
    if (name === failure) throw token;
  };
  const input = {
    get flag() { event('flag'); return flag; },
    get left() { event('left'); return left; },
    get right() { event('right'); return null; },
    get a() { event('a'); return undefined; },
    get b() { event('b'); return 0; },
    get c() { event('c'); return { toString() { event('convert'); return 'value'; } }; },
    get d() { event('d'); return false; },
  };
  const host = {
    observe(value) { assert.equal(this, host); exposed = value; event('observe'); },
    fail(error) { assert.equal(this, host); assert.equal(error, token); event('catch'); return token; },
  };
  if (hostile) Object.defineProperty(Array.prototype, '0', {
    configurable: true, set() { ++setterHits; throw token; },
  });
  let result;
  try { result = collect(input, host); }
  finally { if (hostile) delete Array.prototype[0]; }
  assert.equal(setterHits, 0);
  return { trace, result: result === token ? 'caught' : result,
    exposed: exposed && Object.getOwnPropertyDescriptors(exposed) };
}

const work = mkdtempSync(join(tmpdir(), 'abcd-array-phi-ownership-'));
try {
  let cases = 0;
  for (const [name, body] of Object.entries(variants)) {
    const source = `export function collect(input, host) {
      try {${body}} catch (error) { return host.fail(error); }
    }`;
    const input = join(work, name + '.js');
    writeFileSync(input, source);
    const original = await load(source);
    for (const api of [13, 18, 24]) for (const level of [0, 2]) {
      const output = join(work, `${name}-${api}-${level}`);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', `--record-name=${name}`,
        `--target-api-version=${api}`, `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--debug-artifacts', '--workers', '1']);
      const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = manifest.records.find(item => item.source_status !== 2);
      assert.equal(record.source_status, 0, JSON.stringify(record.source_failure));
      const recovered = await load(readFileSync(join(output, record.source), 'utf8'));
      const failures = [undefined, 'flag', 'left', 'right', 'a', 'b', 'observe', 'c', 'd', 'convert'];
      for (const flag of [false, true]) for (const left of [undefined, null, false, 0, 'left']) {
        for (const failure of failures) for (const hostile of [false, true]) {
          assert.deepEqual(observe(recovered, flag, left, failure, hostile),
            observe(original, flag, left, failure, hostile),
            JSON.stringify({ name, api, level, flag, left, failure, hostile }));
          cases++;
        }
      }
    }
  }
  console.log(`${cases} array field comparisons preserve construction order, own definitions and exceptions`);
} finally {
  rmSync(work, { recursive: true, force: true });
}
