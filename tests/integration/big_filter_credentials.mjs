import assert from 'node:assert/strict';
import {execFileSync, spawnSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';

// The original getter failure enters the inner catch and advances again. On
// re-entry the method still evaluates issuer.toString(), then reads a property
// of undefined. A compacted creator instead attempts to call a missing method.
async function probe(credentialClass, fault, exhausted) {
  const events = [];
  const marker = {};
  let index = 0, calls = 0, keys = 0;
  Object.defineProperty(globalThis.DeCAuthResultKey, 'RK_MESSAGE', {configurable: true, get() {
    events.push('key');
    if (fault === 'payload' && ++keys === 1) throw marker;
    return 'message';
  }});
  const item = {
    type: [],
    get issuer() { events.push('issuer'); return {toString() { events.push('string'); return 'id'; }}; },
    issuanceWithinDays: 1,
  };
  const iterator = {
    next() { events.push('next'); return ++index <= (exhausted ? 1 : 2) ? {value: item, done: false} : {done: true}; },
    get return() {
      events.push('close');
      if (fault === 'getter') throw marker;
      if (fault === 'absent') return undefined;
      return function() {
        events.push(this === iterator ? 'call' : 'wrong receiver');
        ++calls;
        if (calls === 1 && fault === 'call') throw marker;
        if (calls === 1 && fault === 'primitive') return 0;
        return calls === 1 || exhausted ? {done: true} : {done: false, value: item};
      };
    },
  };
  credentialClass.verificableCredentialEnvelopWithHolderDid = async function() {
    events.push(this === credentialClass ? 'helper' : 'wrong receiver');
    return 'vc';
  };
  try {
    const result = await credentialClass.filterVerifiableCredentials(
      'holder', {[Symbol.iterator]() { return iterator; }}, null, [], [], []);
    return [events, result];
  } catch (error) {
    return [events, error.name, error.message];
  }
}

const [engine, sample, semantic, compiler, runner] = process.argv.slice(2);
const directory = mkdtempSync(join(tmpdir(), 'abcd-vc-reentry-'));
try {
  const targets = join(directory, 'entities');
  const output = join(directory, 'output');
  writeFileSync(targets, '9098704\n');
  execFileSync(engine, [sample, output, '--value-source', '--entities', targets]);
  const manifest = JSON.parse(readFileSync(join(output, 'manifest.json')));
  assert.equal(manifest.sha256, 'd22cdea75382a934a3c6a8b80ba5c6d9910dc4d7814e55d305902d28721bb242');
  const [record] = manifest.records;
  assert.equal(record.entity, 9098704);
  assert.equal(record.source_status, 0);
  assert.equal(record.source_complete, true);
  assert.equal(record.source_conditional_bindings, undefined);
  assert.equal(record.source_omitted_members, undefined);
  const text = readFileSync(join(output, record.source), 'utf8');
  assert.match(text, /static async filterVerifiableCredentials\(/);
  const bytes = Buffer.from(text);
  const {positions} = JSON.parse(readFileSync(join(output, record.method_positions)));
  const method = 9099169;
  const methodPositions = positions.filter(span => span.method === method);
  assert.ok(methodPositions.some(s =>
    bytes.subarray(s.begin[0], s.end[0]).includes('verificableCredentialEnvelopWithHolderDid')));
  const inspected = spawnSync(semantic, [sample, String(method), '--function-source'],
    {encoding: 'utf8'});
  assert.ifError(inspected.error);
  assert.equal(inspected.status, 0, inspected.stdout || inspected.stderr);
  const contextual = JSON.parse(inspected.stdout);
  assert.equal(contextual.source_form, 'record');
  assert.equal(contextual.requested_method, method);
  assert.equal(contextual.record, record.entity);
  assert.equal(contextual.source_complete, true);
  assert.equal(contextual.source, text);
  assert.deepEqual(contextual.method_positions, methodPositions);
  if (runner && compiler) {
    // Only replace the imports at the test boundary. Define the dependencies
    // as globals so the harness cannot add captured bindings to the creator.
    const module = text.replace(/^import .*;$/gm, '') + '\n' + probe.toString() + `
globalThis.DeCAuthLogCat = {debug() {}};
globalThis.DeCAuthJsonUtil = {parseObject() {return {getString() {return 'date';}};}};
globalThis.DateUtil = {calculateSecondDifference() {return 86401;}};
globalThis.DeCAuthResultKey = {RK_CODE:'code',RK_MESSAGE:'message'};
globalThis.DeCAuthResultCode = {RV_SUCCESS:0,RV_VC_NEED_UPDATE:2};
globalThis.DIDResult = class {toDataObjResult(value) {return value;}};
(async () => {
  const rows = [];
  for (const fault of ['getter', 'call', 'primitive', 'payload', 'absent', 'ok'])
    for (const exhausted of [true, false]) rows.push(await probe(VCDataHelper, fault, exhausted));
  print(JSON.stringify(rows));
})();
`;
    const path = join(directory, 'vc.js');
    writeFileSync(path, module);
    for (const level of [0, 2]) {
      const name = 'vc' + level;
      const binary = join(directory, name + '.abc');
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js',
        '--target-api-version=18', '--opt-level=' + level, '--output=' + binary, path]);
      const stdout = execFileSync(runner, [binary, name], {encoding: 'utf8'});
      const actual = JSON.parse(stdout.split('\n').find(line => line.startsWith('[[')));
      const first = ['next', 'issuer', 'string', 'helper', 'key'];
      const update = {code: 2, message: 'VC need update'};
      const resumed = events => [[events, {}], [[...events, 'issuer', 'string'], 'TypeError',
        'Cannot read property verificableCredentialEnvelopWithHolderDid of undefined']];
      const failedCall = resumed([...first, 'close', 'call', 'call']);
      const absent = [[...first, 'close'], update];
      const success = [[...first, 'close', 'call'], update];
      assert.deepEqual(actual, [
        ...resumed([...first, 'close', 'next']), ...failedCall, ...failedCall,
        [[...first, 'next'], {}], [[...first, ...first, 'close', 'call'], update],
        absent, absent, success, success,
      ]);
    }
  }
} finally {
  rmSync(directory, {recursive: true, force: true});
}
