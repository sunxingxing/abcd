import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const [engine, sample] = process.argv.slice(2);
const directory = mkdtempSync(join(process.cwd(), 'abcd-close-slot-'));
try {
  const entities = join(directory, 'entities');
  const output = join(directory, 'output');
  writeFileSync(entities, '9703209\n');
  execFileSync(engine, [sample, output, '--value-source', '--entities', entities, '--workers', '8']);
  const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
  assert.equal(manifest.sha256, 'd22cdea75382a934a3c6a8b80ba5c6d9910dc4d7814e55d305902d28721bb242');
  const [record] = manifest.records;
  assert.equal(record.entity, 9703209);
  assert.equal(record.source_complete, false);
  assert.ok(record.approximate_source);
  assert.equal(record.executable, false);
  assert.equal(record.source_approximate, true);
  assert.equal(record.source_status, 5);
  assert.equal(record.source_omitted_members, undefined);
  const source = readFileSync(join(output, record.approximate_source), 'utf8');
  assert.match(source, /doAction\(/);
  assert.match(source, /onSuccess\s*\/\* 近似恢复 \(APPROXIMATE\)/);
  assert.equal(record.source_conditional_bindings.length, 1);
  const [gap] = record.source_conditional_bindings;
  assert.equal(gap.method, 9703882);
  assert.equal(gap.approximation_read_pc, 9638);
  assert.deepEqual(gap.frame_slot_range, {pc: 9638, creator: 9703621, creation_pc: 91, slot: 3, slots: 3});
} finally {
  rmSync(directory, {recursive: true, force: true});
}
