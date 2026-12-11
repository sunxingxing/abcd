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

function mutatedMethod(source) {
  const method = /^let \S+ = (async function e1150\([^\n]+\{\n[\s\S]+?)^\};$/m.exec(source) ??
    /^let \S+ = \{\["e1150"\]: (async function\([^\n]+\{\n[\s\S]+?)^\}\}\["e1150"\];$/m.exec(source);
  assert.ok(method);
  return new Function('local10', 'LogUtil', 'local0', 'SyncResult', 'local8', 'local1',
    `return (${method[1]}});`);
}

function mutatedReference(prepare, logger, tag, SyncResult, loader, notify) {
  return async function(input) {
    await prepare(input);
    logger.info(tag, 'handleDownAtt operation begin');
    let result = new SyncResult();
    let snapshot = result;
    try {
      const params = input.downAttParams;
      logger.info(tag, 'downAttParams: ' + params.attachmentId + '');
      result = await loader.loadAttachment(params.attachmentId, params.contentUri);
      snapshot = result;
      assert.equal(result.code, SyncResult.RESULT_SUCCESS);
      const callee = logger.info;
      const left = 'handleDownAtt end. result, code: ' + result.code + ', msg: ';
      // Only the present-value arrival at PC 619 saves the receiver (v3)
      // into the exception register (v5). The handler uses that physical value.
      snapshot = logger;
      Reflect.apply(callee, logger, [tag, left + result.msg + '']);
    } catch {
      logger.error(tag, 'handleDownAtt error');
      result = snapshot;
      result.code = SyncResult.RESULT_FAILED;
    }
    notify(result.code, input.workerName, input.operateType, input.workerType);
  };
}

async function mutatedTrace(makeMethod, fault) {
  const events = [], thrown = new Error(fault);
  const visit = (event, ...values) => {
    events.push([event, ...values]);
    if (event === fault) throw thrown;
  };
  let loggerReads = 0, resultReads = 0, loggerCode = 1, resultCode = 0;
  const logger = {
    get info() {
      visit('logger.info.' + ++loggerReads);
      if (loggerReads === 3 && fault === 'noncallable') return 0;
      return function(first, text) {
        assert.equal(this, logger);
        assert.equal(first, tag);
        visit('logger.call.' + loggerReads, text);
      };
    },
    error(first, text) { assert.equal(first, tag); visit('logger.error', text); },
    get code() { visit('logger.code'); return loggerCode; },
    set code(value) { visit('logger.write', value); loggerCode = value; },
  };
  const result = {
    get code() { visit('result.code.' + ++resultReads); return resultCode; },
    set code(value) { visit('result.write', value); resultCode = value; },
    get msg() {
      visit('result.msg');
      return {[Symbol.toPrimitive]() { visit('msg.coercion'); return 'ok'; }};
    },
  };
  const input = {downAttParams: {attachmentId: 11, contentUri: 'uri'}, workerName: 'w', operateType: 2, workerType: 3};
  const prepare = value => { assert.equal(value, input); visit('prepare'); };
  class SyncResult {
    static RESULT_SUCCESS = 0;
    static RESULT_FAILED = -1;
  }
  const loader = {loadAttachment(id, uri) { assert.equal(this, loader); visit('load', id, uri); return result; }};
  const notify = (...values) => visit('notify', ...values);
  await makeMethod(prepare, logger, tag, SyncResult, loader, notify)(input);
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
    const {output: alteredOutput, record: negative} = exportRecord(altered, `different-${pc}`);
    if (pc === 619) {
      assert.equal(negative.source_complete, true, JSON.stringify(negative.source_failure));
      const alteredSource = readFileSync(join(alteredOutput, negative.source), 'utf8');
      const emitted = mutatedMethod(alteredSource);
      for (const fault of ['', 'logger.info.3', 'result.code.2', 'result.msg', 'msg.coercion',
        'logger.call.3', 'noncallable']) {
        assert.deepEqual(await mutatedTrace(emitted, fault), await mutatedTrace(mutatedReference, fault), fault);
      }
      continue;
    }
    assert.equal(negative.source_status, 3);
    assert.equal(negative.source_failure.method, 1325260);
    assert.equal(negative.source_failure.pc, 649);
  }
} finally {
  rmSync(work, {recursive: true, force: true});
}
