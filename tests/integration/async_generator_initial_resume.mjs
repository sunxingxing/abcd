import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [structure, compiler, disassemble, build] = process.argv.slice(2);
const root = mkdtempSync(join(build, 'async-generator-entry-'));
const sources = {
  empty: '',
  discarded: 'work();',
  'one-await': 'await work(0);',
  'two-awaits': 'await work(1); await work(2);',
};
const settlements = {
  caught: 'try { work(); } catch (error) { report(error); }',
  'caught-branch': 'try { if (work()) report(5); } catch (error) { report(error); }',
  finalizer: 'try { work(); } finally { report(5); }',
  'conditional-catch': 'if (work) { try { work(); } catch (error) { report(error); } }',
  'nested-finalizer': 'try { try { work(); } finally { report(5); } } catch (error) { report(error); }',
};

async function trace(run, request, failure) {
  const events = [];
  const error = {get then() { assert.fail('an exception reason must remain unassimilated'); }};
  const returned = {};
  const result = {then(resolve) { events.push('return payload'); resolve(returned); }};
  const ignored = {get then() { assert.fail('the first next input must remain ignored'); }};
  const iterator = run(value => {
    events.push(['call', value]);
    if (failure === 'call') throw error;
    return {get then() {
      events.push(['read then', value]);
      return (resolve, reject) => {
        events.push(['await', value]);
        if (failure === 'await') reject(error);
        else resolve({});
      };
    }};
  });
  assert.deepEqual(events, []);
  const pending = request === 'next' ? iterator.next(ignored)
    : request === 'return' ? iterator.return(result) : iterator.throw(error);
  const first = pending.then(value => {
    assert.ok(value.value === returned || value.value === undefined);
    return [value.done, value.value === returned ? 'exact returned value' : undefined];
  }, reason => {
    assert.equal(reason, error);
    return 'exact rejection';
  });
  const following = iterator.next();
  return {first: await first, following: await following, events};
}

function record(input, output) {
  execFileSync(structure, [input, output, '--value-source', '--debug-artifacts', '--workers', '8']);
  const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
  return manifest.records.find(entry => entry.source_status !== 2);
}

const offset = line => Number.parseInt(line.match(/# offset:\s*0x([0-9a-f]+)/i)[1], 16);

function writePatched(bytes, output) {
  const modulus = 65521;
  let low = 1, high = 0;
  for (const value of bytes.subarray(12)) {
    low = (low + value) % modulus;
    high = (high + low) % modulus;
  }
  bytes.writeUInt32LE(high * 65536 + low, 8);
  writeFileSync(output, bytes);
}

function mutate(input, label, assembly, witness) {
  const lines = assembly.split('\n');
  const creation = lines.findIndex(line => /^\s*createasyncgeneratorobj\s/.test(line));
  assert.ok(creation >= 0);
  const relative = lines.slice(creation);
  const bytes = readFileSync(input);
  const nop = 0xd5, load = 0x60, move = 0x44, loadImmediate = 0x62;
  let check;
  if (witness === 'preparation') {
    const literal = relative.findIndex(line => /^\s*ldai\s/.test(line));
    const suspend = relative.findIndex(line => /^\s*suspendgenerator\s/.test(line));
    assert.ok(literal > 0 && literal + 1 < suspend);
    const begin = offset(relative[literal]), end = offset(relative[literal + 1]);
    assert.equal(bytes[begin], loadImmediate);
    assert.match(relative[literal + 1], /^\s*sta\s/);
    bytes.fill(nop, begin, end);
    check = 1; // The retained store reads the removed CREATE accumulator.
  } else {
    const mode = relative.findIndex(line => /^\s*getresumemode\s/.test(line));
    assert.ok(mode > 0 && /^\s*lda\s+a3\s/.test(relative[mode + 1]));
    assert.match(relative[mode + 2], /^\s*callarg/);
    const begin = offset(relative[mode + 1]);
    assert.equal(bytes[begin], load);
    bytes.set([move, 0x11], begin); // mov v1, v1 leaves mode in the accumulator for CALL.
    check = 8;
  }
  const corrupted = join(root, `${label}-${witness}.abc`);
  writePatched(bytes, corrupted);
  const rejected = record(corrupted, join(root, `${label}-${witness}`));
  assert.equal(rejected.source_status, 3);
  assert.ok(rejected.source_failure.causes.some(
    cause => cause.domain.endsWith('GeneratorCompletionCheck') && cause.value === check),
  JSON.stringify(rejected.source_failure));
}

async function settlementTrace(run, request, failure, choice) {
  const events = [];
  const errors = [{}, {}, {}];
  const describe = value => {
    const index = errors.indexOf(value);
    if (index >= 0) return `reason ${index}`;
    if (value instanceof TypeError) return 'TypeError';
    assert.equal(value, 5);
    return value;
  };
  const returned = {};
  const result = {then(resolve) { events.push('return value'); resolve(returned); }};
  const iterator = run(choice === null ? null : () => {
    events.push('work');
    if (failure === 'work') throw errors[0];
    return choice;
  }, value => {
    events.push(['report', describe(value)]);
    if (failure === 'report') throw errors[1];
  });
  assert.deepEqual(events, []);
  const initial = request === 'next' ? iterator.next()
    : request === 'return' ? iterator.return(result) : iterator.throw(errors[2]);
  const first = await initial.then(value => {
    assert.ok(value.value === returned || value.value === undefined);
    return [value.done, value.value === returned ? 'returned' : undefined];
  }, reason => {
    const description = describe(reason);
    assert.equal(typeof description, 'string');
    return [description];
  });
  return {first, next: await iterator.next(), events};
}

function checkStateWitnesses(input, assembly) {
  const lines = assembly.split('\n');
  const create = lines.findIndex(line => /^\s*createasyncgeneratorobj\s/.test(line));
  const copy = lines.slice(create).find(line => /^\s*mov v1, v0\s/.test(line));
  const sourceLoad = lines.slice(create).find(line => /^\s*lda a3\s/.test(line));
  assert.ok(create >= 0 && copy && sourceLoad);
  const raw = readFileSync(input);
  const [copyPc, loadPc] = [offset(copy), offset(sourceLoad)];
  const argument = raw[loadPc + 1];
  assert.ok(argument > 1 && argument < 16);
  assert.deepEqual([...raw.subarray(copyPc, copyPc + 2)], [0x44, 0x01]);
  assert.equal(raw[loadPc], 0x60);
  for (const [name, pc, value] of [
    ['mixed-catch-state', copyPc + 1, (argument << 4) | 1],
    ['retained-state-use', loadPc + 1, 1],
  ]) {
    const changed = Buffer.from(raw);
    changed[pc] = value;
    const variant = join(root, name + '.abc');
    writePatched(changed, variant);
    const rejected = record(variant, join(root, name));
    assert.equal(rejected.source_status, 3, JSON.stringify(rejected));
    assert.ok(rejected.source_failure.causes.some(
      cause => cause.domain.endsWith('GeneratorCompletionCheck')),
    JSON.stringify(rejected.source_failure));
  }
}

let comparisons = 0;
try {
  for (const [name, body] of Object.entries(sources)) {
    const code = `export async function* run(work) { ${body} }`;
    const original = await import('data:text/javascript,' + encodeURIComponent(code));
    const src = join(root, `${name}.js`);
    writeFileSync(src, code);
    for (const opt of [0, 2]) {
      const label = `${name}-O${opt}`;
      const output = join(root, label);
      const abc = `${output}.abc`;
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js',
        '--target-api-version=18', `--opt-level=${opt}`, `--output=${abc}`, src]);
      const published = record(abc, output);
      assert.ok(published?.source_complete, `${label} ${JSON.stringify(published?.source_failure)}`);
      const {run} = await import(pathToFileURL(join(output, published.source)));
      for (const request of ['next', 'return', 'throw'])
        for (const failure of [undefined, 'call', 'await']) {
          const expected = await trace(original.run, request, failure);
          assert.deepEqual(await trace(run, request, failure), expected, `${label} ${request} ${failure}`);
          ++comparisons;
        }
      if (opt === 2 && (name === 'two-awaits' || name === 'discarded')) {
        const assembly = `${output}.asm`;
        execFileSync(disassemble, ['--verbose', abc, assembly]);
        mutate(abc, label, readFileSync(assembly, 'utf8'), name === 'two-awaits' ? 'preparation' : 'resume');
      }
    }
  }
  console.log(`${comparisons} O0/O2 async generator entry traces and two erased accumulator witnesses`);
  let checkedSettlements = 0;
  for (const [name, body] of Object.entries(settlements)) {
    const code = `export async function* run(work, report) { ${body} }`;
    const original = await import('data:text/javascript,' + encodeURIComponent(code));
    const src = join(root, `${name}.js`);
    writeFileSync(src, code);
    for (const opt of [0, 2]) {
      const output = join(root, `${name}-O${opt}`);
      const abc = `${output}.abc`;
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js',
        '--target-api-version=18', `--opt-level=${opt}`, `--output=${abc}`, src]);
      const published = record(abc, output);
      assert.ok(published?.source_complete, `${output} ${JSON.stringify(published?.source_failure)}`);
      const {run} = await import(pathToFileURL(join(output, published.source)));
      for (const request of ['next', 'return', 'throw'])
        for (const failure of [undefined, 'work', 'report'])
          for (const choice of [false, true, null]) {
            assert.deepEqual(await settlementTrace(run, request, failure, choice),
              await settlementTrace(original.run, request, failure, choice),
              `${name} O${opt} ${request} ${failure} ${choice}`);
            ++checkedSettlements;
          }
      if (opt === 2 && name === 'caught') {
        const assembly = `${output}.asm`;
        execFileSync(disassemble, ['--verbose', abc, assembly]);
        checkStateWitnesses(abc, readFileSync(assembly, 'utf8'));
      }
    }
  }
  console.log(`${checkedSettlements} O0/O2 async generator settlement traces and two retained-state witnesses`);
} finally {
  rmSync(root, {recursive: true, force: true});
}
