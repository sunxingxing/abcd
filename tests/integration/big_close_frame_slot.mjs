import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';

const [engine, sample] = process.argv.slice(2);
const directory = mkdtempSync(join(tmpdir(), 'abcd-close-slot-'));
try {
  const entities = join(directory, 'entities');
  const output = join(directory, 'output');
  writeFileSync(entities, '9703209\n');
  execFileSync(engine, [sample, output, '--value-source', '--entities', entities]);
  const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
  assert.equal(manifest.sha256, 'd22cdea75382a934a3c6a8b80ba5c6d9910dc4d7814e55d305902d28721bb242');
  const [record] = manifest.records;
  assert.equal(record.entity, 9703209);
  assert.equal(record.source_complete, false);
  assert.ok(record.incomplete_source);
  const [gap] = record.source_omitted_members;
  assert.equal(gap.method, 9703882);
  assert.deepEqual(gap.frame_slot_range, {pc: 9638, creator: 9703621, creation_pc: 91, slot: 3, slots: 3});
} finally {
  rmSync(directory, {recursive: true, force: true});
}
