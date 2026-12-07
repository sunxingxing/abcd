import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {existsSync, mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join, relative} from 'node:path';

const [engine, sample, compiler] = process.argv.slice(2);
const record = 163237;
const method = 167701;
const pc = 1019;
const directory = mkdtempSync(join(process.cwd(), 'abcd-contact-frame-'));

try {
  const entities = join(directory, 'entities.txt');
  writeFileSync(entities, record + '\n');
  const run = (name, options) => {
    const output = join(directory, name);
    execFileSync(engine, [sample, output, '--workers', '8', '--entities', entities, ...options],
      {env: {...process.env, ABCD_DEBUG_ARTIFACTS: '0'}});
    return output;
  };

  const debug = run('debug', ['--debug-artifacts']);
  const {records} = JSON.parse(readFileSync(join(debug, 'manifest.json'), 'utf8'));
  assert.deepEqual(records.map(row => row.entity), [record]);
  const [row] = records;
  assert.equal(row.source_complete, false);
  assert.equal(row.source_failure, undefined);
  assert.equal(row.source_omitted_members, undefined);
  const bytes = readFileSync(join(debug, row.incomplete_source));
  const source = bytes.toString('utf8');
  assert.match(source, /async insertDataByPullDown\(\)/);
  assert.match(source, /async refreshCallLog\(/);

  const {positions} = JSON.parse(readFileSync(join(debug, row.method_positions), 'utf8'));
  const gaps = positions.filter(span => span.method === method && span.origin_kind === 'recovery_gap');
  assert.deepEqual(gaps.map(span => span.pc), [pc]);
  const [span] = gaps;
  const marker = bytes.subarray(span.begin[0], span.end[0]).toString();
  assert.equal(marker, '/* UNRECOVERED: unresolved binding; PC 1019 */');
  // The getter immediately before the invalid frame selection remains in the
  // catch. The working analysis exit is represented by the gap, not a return.
  assert.match(source, /LogUtils\.e;\n\s*\/\* UNRECOVERED: unresolved binding; PC 1019 \*\/\n\s*\}/);

  const plain = run('plain', []);
  assert.deepEqual(readFileSync(join(plain, relative('sources', row.incomplete_source))), bytes);

  if (compiler && existsSync(compiler)) {
    // The compact lowering can absorb the working exit into a shared tail.
    // A failed gap placement must leave the verified member omission usable.
    for (const opt of [0, 2]) {
      for (const asynchronous of [false, true]) {
        const name = `popped_frame_${asynchronous ? 'async' : 'sync'}_O${opt}`;
        const file = join(directory, `${name}.js`);
        const abc = join(directory, `${name}.abc`);
        writeFileSync(file, `const tag = {};
export class Contacts {
  ${asynchronous ? 'async ' : ''}run(n, capture, stop, close, update, report) {
    try {
      try {
        for (let i = 0; i < n; ++i) {
          capture(() => i);
          if (stop(i)) return i;
          ${asynchronous ? 'await ' : ''}update(i);
        }
      } finally {
        close();
      }
    } catch (error) {
      return report(error, tag);
    }
  }
}
`);
        execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', `--record-name=${name}`,
          `--opt-level=${opt}`, `--output=${abc}`, file]);
        const output = join(directory, name);
        execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
        const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
        const emitted = records.filter(record => record.source || record.incomplete_source);
        assert.equal(emitted.length, 1, JSON.stringify(records.at(-1).source_failure));
      }
    }
  }
} finally {
  rmSync(directory, {recursive: true, force: true});
}
