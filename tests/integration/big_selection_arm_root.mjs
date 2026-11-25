import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';

const [engine, sample] = process.argv.slice(2);
const directory = mkdtempSync(join(tmpdir(), 'abcd-selection-arm-root-'));
try {
  const entities = join(directory, 'entities');
  const output = join(directory, 'output');
  writeFileSync(entities, '10315656\n');
  execFileSync(engine, [sample, output, '--value-source', '--entities', entities]);
  const manifest = JSON.parse(readFileSync(join(output, 'manifest.json')));
  assert.equal(manifest.sha256, 'd22cdea75382a934a3c6a8b80ba5c6d9910dc4d7814e55d305902d28721bb242');
  const [record] = manifest.records;
  assert.equal(record.entity, 10315656);
  assert.equal(record.source_status, 0, JSON.stringify(record.source_failure ?? record.source_omitted_members));
  assert.equal(record.source_complete, true);
  const source = readFileSync(join(output, record.source));
  const {positions} = JSON.parse(readFileSync(join(output, record.method_positions)));
  const method = positions.filter(span => span.method === 10316124);
  const text = span => source.subarray(span.begin[0], span.end[0]).toString('utf8');
  const read = method.find(span => span.pc === 5456 && text(span) === 'OffscreenCanvas');
  assert.ok(read, 'the constructor lookup needs its own original occurrence');
  assert.ok(method.some(span => span.pc === 5410 && /^if\s*\(/.test(text(span)) &&
    span.begin[0] < read.begin[0] && read.end[0] < span.end[0]),
  'the lookup must remain conditional, before the selected constructor operands');
} finally {
  rmSync(directory, {recursive: true, force: true});
}
