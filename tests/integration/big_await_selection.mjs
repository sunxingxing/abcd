import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const [engine, abc] = process.argv.slice(2);
const directory = mkdtempSync(join(process.cwd(), 'abcd-await-selection-'));
try {
  const entities = join(directory, 'entities');
  const output = join(directory, 'output');
  writeFileSync(entities, '12916250\n14398372\n');
  execFileSync(engine, [abc, output, '--value-source', '--entities', entities, '--workers', '8']);
  const manifest = JSON.parse(readFileSync(join(output, 'manifest.json')));
  assert.equal(manifest.sha256, 'd22cdea75382a934a3c6a8b80ba5c6d9910dc4d7814e55d305902d28721bb242');
  const expressionsFor = (entity, method) => {
    const record = manifest.records.find(row => row.entity === entity);
    assert.ok(record, `missing record ${entity}`);
    assert.equal(record.source_complete, true, JSON.stringify(record.source_failure));
    const source = readFileSync(join(output, record.source));
    const {positions} = JSON.parse(readFileSync(join(output, record.method_positions)));
    return pc => positions
      .filter(span => span.method === method && span.pc === pc)
      .map(span => source.subarray(span.begin[0], span.end[0]).toString());
  };
  // The selected prefix and call are distinct bytecode occurrences inside the
  // same native await. Neither join input should need a standalone phi binding.
  const expressionsAt = expressionsFor(14398372, 14398972);
  for (const pc of [1054, 1071])
    assert.ok(expressionsAt(pc).some(text => /\?\.checkUserStatus\(/.test(text)), `PC ${pc}`);
  assert.ok(expressionsAt(1075).some(text => /^await\s+.*\?\.checkUserStatus\(/.test(text)));

  // An uncaught nested call leaves the optional chain with its native await.
  const widgetExpressionsAt = expressionsFor(12916250, 12917210);
  assert.ok(widgetExpressionsAt(363).some(text => /^await\s+.*\?\.readComponentResource\(/.test(text)));
} finally {
  rmSync(directory, {recursive: true, force: true});
}
