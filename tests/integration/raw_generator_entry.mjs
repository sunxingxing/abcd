import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';

const [structure, semantic, fixtures] = process.argv.slice(2);
const directory = mkdtempSync(join(tmpdir(), 'abcd-raw-generator-entry-'));
const variants = [
  {name: 'buffer-O0', method: 0x1d0, entry: 0x350, pc: 6},
  {name: 'parameter-O2', method: 0x1db, entry: 0x37e, pc: 39},
  {name: 'exception-O0', method: 0x1d7, entry: 0x361, pc: 6},
];

function checksum(input) {
  let a = 1, b = 0;
  for (const value of input.subarray(12)) {
    a = (a + value) % 65521;
    b = (b + a) % 65521;
  }
  input.writeUInt32LE(b * 65536 + a, 8);
}

function exportRecord(input, label, entity) {
  const output = join(directory, label);
  execFileSync(structure, [input, output, '--debug-artifacts'], {encoding: 'utf8'});
  const rows = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8')).records;
  const matched = rows.filter(row => entity === undefined ? row.source_status !== 2 : row.entity === entity);
  assert.equal(matched.length, 1);
  return {row: matched[0], output};
}

try {
  const original = join(fixtures, 'buffer-O0.abc');
  const complete = exportRecord(original, 'complete');
  assert.equal(complete.row.source_status, 0);
  const text = readFileSync(join(complete.output, complete.row.source), 'utf8');
  const {Sample} = await import(`data:text/javascript,${encodeURIComponent(text)}`);
  assert.deepEqual([...new Sample().iterate()], [3]);
  for (const {name, method, entry, pc} of variants) {
    const bytes = readFileSync(join(fixtures, `${name}.abc`));
    // Keep the class member, function length and instructions byte-identical.
    // In the method flags ULEB, replace GENERATOR_FUNCTION with NONE.
    assert.deepEqual([...bytes.subarray(method + 8, method + 10)], [0x88, 0x06]);
    bytes[method + 9] = 0;
    checksum(bytes);
    const input = join(directory, `${name}.abc`);
    writeFileSync(input, bytes);
    const {row, output} = exportRecord(input, name);
    assert.equal(row.source_status, 4, JSON.stringify(row));
    assert.equal(row.source_complete, false);
    const [gap] = row.source_omitted_members;
    assert.equal(row.source_omitted_members.length, 1);
    assert.equal(gap.method, method);
    assert.equal(gap.pc, pc);
    assert.equal(gap.working_pc, pc);
    assert.deepEqual(gap.causes, [{domain: 'abcd::analysis::SemanticError', value: 8}]);
    const source = readFileSync(join(output, row.incomplete_source), 'utf8');
    const cli = JSON.parse(execFileSync(semantic, [input, String(method), '--record-source'], {encoding: 'utf8'}));
    assert.equal(cli.source, source);
    assert.deepEqual(cli.source_omitted_members, row.source_omitted_members);
    assert.match(source, /INCOMPLETE class: unrecovered members/);
    assert.match(source, /UNRECOVERED class member [^\n]*"iterate"/);
    assert.ok(source.includes(`unnormalized generator entry at PC ${pc}`));
    assert.doesNotMatch(source, /\biterate\s*\(/);
    const {Sample} = await import(`data:text/javascript,${encodeURIComponent(source)}`);
    assert.equal(new Sample().another(4), 5);

    // A malformed register is a different input failure, even at the same PC.
    assert.equal(bytes[entry], 0xb1);
    bytes[entry + 1] = 0xff;
    checksum(bytes);
    const broken = join(directory, `${name}-broken.abc`);
    writeFileSync(broken, bytes);
    const refused = exportRecord(broken, `${name}-broken`, row.entity).row;
    assert.equal(refused.source_status, 3);
    assert.equal(refused.source_omitted_members, undefined);
  }
} finally {
  rmSync(directory, {recursive: true, force: true});
}
