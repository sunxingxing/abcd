import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {fileURLToPath} from 'node:url';

const [engine, compiler] = process.argv.slice(2);
// After either inner break, normal control advances the outer iterator.
const source = `
export function breakAtMatch(groups, values, visit) {
  for (const group of groups)
    for (const item of values(group)) if (visit(item)) break;
  return 4;
}
export function breakAfterReport(groups, values, visit) {
  for (const group of groups) {
    for (const item of values(group)) {
      if (!visit(item)) continue;
      visit(group, item);
      break;
    }
  }
  return 4;
}`;

const scratch = mkdtempSync(join(tmpdir(), 'abcd-nested-iterator-break-'));
try {
  const input = join(scratch, 'nested_break.js');
  const output = join(scratch, 'export');
  const abc = join(scratch, 'nested_break.abc');
  writeFileSync(input, source);
  execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=18',
    '--opt-level=2', `--output=${abc}`, input]);
  execFileSync(engine, [abc, output, '--value-source']);
  const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
  const [record] = manifest.records.filter(row => row.source_status !== 2);
  assert.equal(record.source_complete, true, JSON.stringify(record.source_failure));
  const harness = fileURLToPath(new URL('./completion_ports.mjs', import.meta.url));
  const result = JSON.parse(execFileSync(process.execPath, [harness, input, join(output, record.source)], {encoding: 'utf8'}));
  console.log(`${result.cases} nested iterator break behavior comparisons`);
} finally {
  rmSync(scratch, {recursive: true, force: true});
}
