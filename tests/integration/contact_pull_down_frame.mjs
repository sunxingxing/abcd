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
  assert.equal(row.source_complete, true);
  assert.equal(row.source_failure, undefined);
  assert.equal(row.source_omitted_members, undefined);
  assert.equal(row.source_conditional_bindings, undefined);
  const path = join(debug, row.source);
  const bytes = readFileSync(path);
  const source = bytes.toString('utf8');
  assert.match(source, /async insertDataByPullDown\(\)/);
  assert.match(source, /async refreshCallLog\(/);

  const {positions} = JSON.parse(readFileSync(join(debug, row.method_positions), 'utf8'));
  const methodPositions = positions.filter(span => span.method === method);
  assert.equal(methodPositions.some(span => span.origin_kind === 'recovery_gap'), false);
  const textAt = offset => methodPositions.filter(span => span.pc === offset && span.origin_kind === 'instruction')
    .map(span => bytes.subarray(span.begin[0], span.end[0]).toString());
  const [selection] = textAt(pc);
  assert.match(selection, /^\(\$frameClosed \? function\(\) \{ "use sendable"; \}\.constructor : \$local\d+\)$/);
  assert.ok(textAt(556).some(text => text.endsWith('.isClosed')));
  assert.ok(textAt(576).some(text => text.endsWith('.close')));
  assert.ok(textAt(580).some(text => text.endsWith('.close()')));
  assert.ok(textAt(1013).includes('LogUtils.e'));

  const plain = run('plain', []);
  assert.deepEqual(readFileSync(join(plain, relative('sources', row.source))), bytes);

  if (compiler && existsSync(compiler)) {
    for (const opt of [0, 2]) {
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=ts', '--record-name=contactsFrame',
        `--opt-level=${opt}`, `--output=${join(directory, `published-O${opt}.abc`)}`, path]);
    }
    // A compact lowering may require a different capture ancestry. Retain
    // the verified partial source whenever the native choice cannot be proved.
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
