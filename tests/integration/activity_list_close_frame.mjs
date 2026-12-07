import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {existsSync, mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join, relative} from 'node:path';

const [engine, sample, compiler] = process.argv.slice(2);
const entity = 6719920;
const method = 6721264;
const directory = mkdtempSync(join(process.cwd(), 'abcd-activity-close-frame-'));
try {
  const selection = join(directory, 'entities.txt');
  writeFileSync(selection, entity + '\n');
  function exportTo(name, flags) {
    const out = join(directory, name);
    execFileSync(engine, [sample, out, '--workers', '8', '--entities', selection, ...flags],
      {env: {...process.env, ABCD_DEBUG_ARTIFACTS: '0'}});
    return out;
  }
  const debug = exportTo('debug', ['--debug-artifacts']);
  const {records} = JSON.parse(readFileSync(join(debug, 'manifest.json'), 'utf8'));
  assert.deepEqual(records.map(row => row.entity), [entity]);
  const [record] = records;
  assert.equal(record.source_complete, true, JSON.stringify(record));
  assert.equal(record.source_language, 'arkts');
  assert.equal(record.source_conditional_bindings, undefined);
  const path = join(debug, record.source);
  const bytes = readFileSync(path);
  const source = bytes.toString();
  assert.match(source, /async loadActivities\(\)/);
  assert.match(source, /\$frameClosed = true;\s+break \$exit\d+;/);

  const {positions} = JSON.parse(readFileSync(join(debug, record.method_positions), 'utf8'));
  function reads(pc) {
    return positions.filter(span => span.method === method && span.pc === pc && span.origin_kind === 'instruction')
      .map(span => bytes.subarray(span.begin[0], span.end[0]).toString());
  }
  assert.ok(reads(30550).some(text => /\$frameClosed \? \$local\d+ : \$local\d+/.test(text)));
  for (const pc of [30642, 30782])
    assert.ok(reads(pc).some(text => /\$frameClosed \? function\(\) \{ "use sendable"; \}\.constructor/.test(text)), pc);

  const plain = exportTo('plain', []);
  assert.deepEqual(readFileSync(join(plain, relative('sources', record.source))), bytes);
  if (compiler && existsSync(compiler)) {
    for (const level of [0, 2])
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=ts', '--target-api-version=24',
        `--opt-level=${level}`, `--output=${join(directory, `recompiled-O${level}.abc`)}`, path]);
  }
} finally {
  rmSync(directory, {recursive: true, force: true});
}
