import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';

const [engine, sample] = process.argv.slice(2);
const entity = 11251858;
const root = mkdtempSync(join(tmpdir(), 'abcd-chat-media-call-'));
try {
  const targets = join(root, 'entities');
  const output = join(root, 'output');
  writeFileSync(targets, `${entity}\n`);
  execFileSync(engine, [sample, output, '--value-source', '--entities', targets], {timeout: 60_000});
  const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
  assert.equal(manifest.sha256, 'd22cdea75382a934a3c6a8b80ba5c6d9910dc4d7814e55d305902d28721bb242');
  assert.deepEqual(manifest.records.map(record => record.entity), [entity]);
  const [record] = manifest.records;
  assert.equal(record.source_status, 0, JSON.stringify(record.source_failure));
  assert.equal(record.source_complete, true);
  const source = join(output, record.source);
  const bytes = readFileSync(source);
  const {positions} = JSON.parse(readFileSync(join(output, record.method_positions), 'utf8'));
  for (const [id, anchor] of [[11252961, 'currentDuration'], [11253599, 'primaryKey']]) {
    assert.ok(positions.some(span => span.method === id &&
      bytes.subarray(span.begin[0], span.end[0]).includes(anchor)), `method ${id} has no mapping for ${anchor}`);
  }
  execFileSync(process.execPath, ['--check', source]);
} finally {
  rmSync(root, {recursive: true, force: true});
}
