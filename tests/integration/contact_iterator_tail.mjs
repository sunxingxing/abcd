import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const [engine, sample] = process.argv.slice(2);
const record = 56589;
const method = 57177;
const directory = mkdtempSync(join(process.cwd(), 'abcd-contact-iterator-tail-'));

try {
  const entities = join(directory, 'entities.txt');
  const output = join(directory, 'output');
  writeFileSync(entities, record + '\n');
  execFileSync(engine, [sample, output, '--workers', '8', '--debug-artifacts', '--entities', entities]);
  const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
  assert.deepEqual(records.map(row => row.entity), [record]);
  const [row] = records;
  assert.equal(row.source_complete, true, JSON.stringify(row.source_omitted_members ?? row.source_failure));
  const source = readFileSync(join(output, row.source));
  execFileSync(process.execPath, ['--input-type=module', '--check'], {input: source});
  const {positions} = JSON.parse(readFileSync(join(output, row.method_positions), 'utf8'));
  const original = pc => {
    const spans = positions.filter(at => at.method === method && at.pc === pc && at.origin_kind === 'instruction');
    assert.equal(spans.length, 1, String(pc));
    const [span] = spans;
    return {begin: span.begin[0], end: span.end[0], text: source.subarray(span.begin[0], span.end[0]).toString()};
  };

  const loop = original(17925);
  assert.deepEqual(original(18056), loop);
  assert.match(loop.text, /^for \(.* of /);
  assert.match(loop.text, /\bbreak \b[A-Za-z_]\w*;/);

  // Both original tail guards jump after this iterator has finished. A label
  // that wraps those guards in its body would close the iterator again.
  const first = original(21422);
  const second = original(21587);
  assert.ok(loop.end <= first.begin && first.end <= second.begin);
  const target = at => at.text.match(/\bbreak (\b[A-Za-z_]\w*);/)?.[1];
  assert.ok(target(first));
  assert.equal(target(first), target(second));
  assert.notEqual(target(first), target(loop));

  const sharedExit = original(23279);
  assert.ok(second.end < sharedExit.begin);
  assert.equal(sharedExit.begin, sharedExit.end);
} finally {
  rmSync(directory, {recursive: true, force: true});
}
