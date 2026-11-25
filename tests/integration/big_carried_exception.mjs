import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';

const [engine, sample] = process.argv.slice(2);
const directory = mkdtempSync(join(tmpdir(), 'abcd-carried-exception-'));
try {
  const entities = join(directory, 'entities');
  const output = join(directory, 'output');
  writeFileSync(entities, '14925575\n');
  execFileSync(engine, [sample, output, '--value-source', '--entities', entities]);
  const manifest = JSON.parse(readFileSync(join(output, 'manifest.json')));
  assert.equal(manifest.sha256, 'd22cdea75382a934a3c6a8b80ba5c6d9910dc4d7814e55d305902d28721bb242');
  const [record] = manifest.records;
  assert.equal(record.entity, 14925575);
  assert.equal(record.source_status, 0, JSON.stringify(record.source_printing));
  assert.equal(record.source_complete, true);
  const source = readFileSync(join(output, record.source));
  assert.match(source.toString('utf8'), /static async checkPureInImage\(/);
  const {positions} = JSON.parse(readFileSync(join(output, record.method_positions)));
  const method = positions.filter(span => span.method === 14926604);
  // The native read, TDZ guard, and checked invocation all remain attributed
  // to the recovered function after the final binding recovery passes.
  for (const pc of [703, 707, 713]) {
    assert.ok(method.some(span => span.pc === pc), `missing original PC ${pc}`);
  }
} finally {
  rmSync(directory, {recursive: true, force: true});
}
