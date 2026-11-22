import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [structure, compiler] = process.argv.slice(2);
const root = mkdtempSync(join(tmpdir(), 'abcd-class-initializer-captures-'));
const exportModule = (name, source, optimization) => {
  const path = join(root, name + '.js');
  const abc = join(root, name + '.abc');
  const output = join(root, name);
  writeFileSync(path, source);
  execFileSync(compiler, ['--module', '--merge-abc', '--target-api-version=12',
    '--opt-level=' + optimization, '--output=' + abc, path]);
  execFileSync(structure, [abc, output, '--value-source']);
  const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
  const record = manifest.records.find(record => record.source_status !== 2);
  return {record, output};
};
const read = ({record, output}) => {
  assert.ok(record?.source_complete, JSON.stringify(record));
  return import(pathToFileURL(join(output, record.source)));
};

try {
  for (const optimization of [0, 2]) {
    const suffix = '-O' + optimization;
    const {Fields, values, set} = await read(exportModule('capture' + suffix, `
      class Local {}
      let current = 1;
      const trace = [];
      function read() { trace.push(current); return current; }
      export class Fields {
        static first = read();
        static { current = 2; }
        static second = read();
        static type = Local;
        static member = new Local();
        instance = current;
      }
      export function set(value) { current = value; }
      export function values() { return trace; }
    `, optimization));

    assert.equal(Fields.first, 1);
    assert.equal(Fields.second, 2);
    assert.equal(Fields.member.constructor, Fields.type);
    assert.deepEqual(values(), [1, 2]);
    const first = new Fields();
    const marker = {};
    set(marker);
    assert.equal(new Fields().instance, marker);
    assert.equal(first.instance, 2);
    assert.equal(Fields.second, 2);
    assert.deepEqual(values(), [1, 2]);

    const late = exportModule('tdz' + suffix, `
      export default class Fields { static value = Later; }
      class Later {}
    `, optimization);
    if (late.record.source_complete)
      await assert.rejects(read(late), ReferenceError);
    else
      assert.equal(late.record.source_status, 3);
  }
} finally {
  rmSync(root, {recursive: true, force: true});
}
