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
  const positionsFor = (entity, method) => {
    const record = manifest.records.find(row => row.entity === entity);
    assert.ok(record, `missing record ${entity}`);
    assert.equal(record.source_complete, true, JSON.stringify(record.source_failure));
    const source = readFileSync(join(output, record.source));
    const {positions} = JSON.parse(readFileSync(join(output, record.method_positions)));
    const spansAt = pc => positions.filter(span => span.method === method && span.pc === pc &&
      span.origin_kind === 'instruction');
    const textOf = span => source.subarray(span.begin[0], span.end[0]).toString();
    return {source, spansAt, textOf, expressionsAt: pc => spansAt(pc).map(textOf)};
  };
  // The selected prefix and call are distinct bytecode occurrences inside the
  // same native await. Neither join input should need a standalone phi binding.
  const {expressionsAt} = positionsFor(14398372, 14398972);
  for (const pc of [1054, 1071])
    assert.ok(expressionsAt(pc).some(text => /\?\.checkUserStatus\(/.test(text)), `PC ${pc}`);
  assert.ok(expressionsAt(1075).some(text => /^await\s+.*\?\.checkUserStatus\(/.test(text)));

  // The uncaught call is still optional and feeds the same native await.
  // A named result is valid when nothing executes between the store and await.
  const widget = positionsFor(12916250, 12917210);
  const call = widget.spansAt(348).find(span => /\?\.readComponentResource\(/.test(widget.textOf(span)));
  const awaited = widget.spansAt(363).find(span => /^await\s/.test(widget.textOf(span)));
  assert.ok(call && awaited);
  if (!(awaited.begin[0] <= call.begin[0] && call.end[0] <= awaited.end[0])) {
    const store = widget.spansAt(301).find(span =>
      span.begin[0] <= call.begin[0] && call.end[0] <= span.end[0]);
    assert.ok(store && store.end[0] <= awaited.begin[0]);
    const assigned = /^(?:const |let )?([\w$]+)\s*=/.exec(widget.textOf(store));
    assert.ok(assigned);
    assert.equal(widget.textOf(awaited).replace(/^await\s+/, ''), assigned[1]);
    const between = widget.source.subarray(store.end[0], awaited.begin[0]).toString();
    assert.match(between, /^;?\s*(?:(?:const|let)\s+)?[\w$]+\s*=\s*$/);
  }
} finally {
  rmSync(directory, {recursive: true, force: true});
}
