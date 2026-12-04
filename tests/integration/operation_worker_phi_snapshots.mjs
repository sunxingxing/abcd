import assert from 'node:assert/strict';
import { execFileSync } from 'node:child_process';
import { createHash } from 'node:crypto';
import { mkdtempSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { join } from 'node:path';

const [engine, sample, build] = process.argv.slice(2);
const work = mkdtempSync(join(build, 'operation-worker-phi-snapshots-'));
const input = readFileSync(sample);
const id = 1324847;
const tag = Symbol('captured tag');
const selection = join(work, 'entities.txt');
writeFileSync(selection, `${id}\n`);

function exportRecord(file, name) {
  const output = join(work, name);
  execFileSync(engine, [file, output, '--workers', '8', '--value-source', '--debug-artifacts',
    '--entities', selection]);
  const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
  assert.equal(records.length, 1);
  assert.equal(records[0].entity, id);
  return {output, record: records[0]};
}

// Independent evaluation order from the raw member read, TDZ guard,
// optional branches, additions and receiver-sensitive call at PCs 556–649.
function original(logger, result, initialize) {
  function call() {
    const callee = logger.info;
    const first = captured;
    const code = result == null ? undefined : result.code;
    const left = 'handleDownAtt end. result, code: ' + code + ', msg: ';
    const msg = result == null ? undefined : result.msg;
    Reflect.apply(callee, logger, [first, left + msg + '']);
  }
  if (!initialize) return call();
  let captured = tag;
  return call();
}

function trace(call, trigger) {
  const events = [];
  const thrown = new Error(trigger);
  function effect(event) {
    events.push(event);
    if (event === trigger) throw thrown;
  }
  const logger = {get info() {
    effect('member');
    if (trigger === 'not-callable') return 42;
    return function(first, value) {
      assert.equal(this, logger);
      assert.equal(first, tag);
      events.push(value);
      effect('call');
    };
  }};
  const result = {};
  for (const key of ['code', 'msg']) {
    Object.defineProperty(result, key, {get() {
      effect(key);
      return {[Symbol.toPrimitive]() { effect(key + '-coercion'); return key; }};
    }});
  }
  const receiver = trigger === 'null' ? null : trigger === 'undefined' ? undefined :
    trigger === 'zero' ? 0 : result;
  try {
    call(logger, receiver, trigger !== 'tdz');
  } catch (error) {
    events.push(error === thrown ? 'same-error' : error.name);
  }
  return events;
}

try {
  assert.equal(createHash('sha256').update(input).digest('hex'),
    '2eb16562bafe1c46fcdd85fc66f14ce22b0f654c3a8d45fbd2a73c34aaf03fc5');
  const {output, record} = exportRecord(sample, 'original');
  assert.equal(record.source_complete, true, JSON.stringify(record.source_failure));
  const text = readFileSync(join(output, record.source), 'utf8');
  const call = text.split('\n').find(line => line.includes('handleDownAtt end. result, code:'));
  const operands = call?.match(/LogUtil\.info\(([$\w]+),.*?([$\w]+)\?\.code.*?([$\w]+)\?\.msg/);
  assert.ok(operands, call);
  const [, captured, base, other] = operands;
  assert.equal(base, other);
  const recovered = new Function('LogUtil', base, 'initialize', 'tag',
    `const run = () => { ${call} };
     if (!initialize) return run();
     let ${captured} = tag;
     return run();`);
  for (const cause of ['normal', 'null', 'undefined', 'zero', 'tdz', 'member', 'code',
    'code-coercion', 'msg', 'msg-coercion', 'call', 'not-callable']) {
    assert.deepEqual(trace((...args) => recovered(...args, tag), cause), trace(original, cause), cause);
  }

  // The fixed corpus fingerprint identifies the disassembled V4_V4 MOVs.
  // Independently change the initial save or one of two later arrivals.
  for (const [pc, offset] of [[544, 9601509], [619, 9601584], [623, 9601588]]) {
    const bytes = Buffer.from(input);
    assert.deepEqual([...bytes.subarray(offset - 1, offset + 1)], [0x44, 0x45]);
    bytes[offset] = 0x35;
    let a = 1, b = 0;
    for (const byte of bytes.subarray(12)) {
      a = (a + byte) % 65521;
      b = (b + a) % 65521;
    }
    bytes.writeUInt32LE(b * 65536 + a, 8);
    const altered = join(work, `save-${pc}.abc`);
    writeFileSync(altered, bytes);
    const negative = exportRecord(altered, `different-${pc}`).record;
    assert.equal(negative.source_status, 3);
    assert.equal(negative.source_failure.method, 1325260);
    assert.equal(negative.source_failure.pc, 649);
  }
} finally {
  rmSync(work, {recursive: true, force: true});
}
