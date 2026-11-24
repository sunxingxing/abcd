import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';

// The original getter failure enters the inner catch and advances again. On
// re-entry the method still evaluates issuer.toString(), then reads a property
// of undefined. A compacted creator instead attempts to call a missing method.
async function probe(credentialClass, exhausted) {
  const events = [];
  const marker = {};
  let index = 0;
  const item = {
    type: [],
    get issuer() { events.push('issuer'); return {toString() { events.push('string'); return 'id'; }}; },
    issuanceWithinDays: 1,
  };
  const iterator = {
    next() { events.push('next'); return ++index <= (exhausted ? 1 : 2) ? {value: item, done: false} : {done: true}; },
    get return() { events.push('close'); throw marker; },
  };
  credentialClass.verificableCredentialEnvelopWithHolderDid = async () => {
    events.push('helper');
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

const [engine, sample, compiler, runner] = process.argv.slice(2);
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
  const text = readFileSync(join(output, record.source ?? record.incomplete_source), 'utf8');
  assert.match(text, /static async filterVerifiableCredentials\(/);
  assert.equal(record.source_omitted_members?.some(m => m.method === 9099169) ?? false, false);
  const bytes = Buffer.from(text);
  const {positions} = JSON.parse(readFileSync(join(output, record.method_positions)));
  assert.ok(positions.some(s => s.method === 9099169 &&
    bytes.subarray(s.begin[0], s.end[0]).includes('verificableCredentialEnvelopWithHolderDid')));
  if (record.source_complete === false) {
    assert.ok(record.source_conditional_bindings.some(b => b.method === 9099169 && b.pc === 5560));
  }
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
(async () => { print(JSON.stringify([await probe(VCDataHelper, true), await probe(VCDataHelper, false)])); })();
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
      const first = ['next', 'issuer', 'string', 'helper', 'close', 'next'];
      assert.deepEqual(actual, [[first, {}], [[...first, 'issuer', 'string'], 'TypeError',
        'Cannot read property verificableCredentialEnvelopWithHolderDid of undefined']]);
    }
  }
} finally {
  rmSync(directory, {recursive: true, force: true});
}
