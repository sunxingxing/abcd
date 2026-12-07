import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const [engine, sample, build] = process.argv.slice(2);
const work = mkdtempSync(join(build, 'staged-file-entry-'));
const entity = 839800;
const method = 840193;

function recovered() {
  const selection = join(work, 'selection.txt');
  const output = join(work, 'record');
  writeFileSync(selection, `${entity}\n`);
  execFileSync(engine, [sample, output, '--workers', '8', '--debug-artifacts', '--entities', selection]);
  const {records: [record]} = JSON.parse(readFileSync(join(output, 'manifest.json')));
  assert.equal(record.entity, entity);
  assert.equal(record.source_complete, true, JSON.stringify(record.source_failure));
  const path = join(output, record.source);
  execFileSync(process.execPath, ['--check', path]);
  const source = readFileSync(path);
  const positionFile = record.source.replace(/^sources\//, 'positions/').replace(/\.mjs$/, '.method-positions.json');
  const {positions} = JSON.parse(readFileSync(join(output, positionFile)));
  const at = pc => {
    const rows = positions.filter(row => row.method === method && row.pc === pc && row.origin_kind === 'instruction');
    assert.equal(rows.length, 1, `method ${method}, PC ${pc}`);
    return rows[0];
  };
  const array = at(382), allocation = at(386), store = at(670);
  assert.deepEqual(allocation.begin, store.begin);
  assert.deepEqual(allocation.end, store.end);
  assert.ok(array.begin[0] < allocation.begin[0] && allocation.end[0] < array.end[0]);
  const text = source.subarray(array.begin[0], array.end[0]).toString();
  const file = /([\w$]+)\?\.fullName/.exec(text)?.[1];
  const options = /([\w$]+)\.fileFormKey/.exec(text)?.[1];
  const types = /([\w$]+)\.get\(/.exec(text)?.[1];
  const prefix = new RegExp(`([\\w$]+) \\+ ${file?.replaceAll('$', '\\$')}\\?\\.fullName`).exec(text)?.[1];
  assert.ok(file && options && types && prefix);
  const writes = [...new Set(Array.from(text.matchAll(/([\w$]+) = /g), match => match[1]))];
  const locals = writes.length ? `let ${writes.join(', ')};\n` : '';
  return new Function(file, options, types, prefix, `${locals}return (${text});`);
}

function original(file, options, types, prefix) {
  return [{
    filename: file?.fullName || '',
    name: options.fileFormKey ?? 'file',
    uri: prefix + file?.fullName || '',
    type: types.get(file?.fileSuffix || '') ?? (file?.fileSuffix || ''),
  }];
}

function observe(run, hasFile, key, mime, failing) {
  const steps = [];
  const failure = Symbol('getter error');
  const step = name => {
    steps.push(name);
    if (steps.length === failing) throw failure;
  };
  let names = 0, suffixes = 0;
  const file = hasFile ? {
    get fullName() { step('name'); return ++names === 1 ? 'first' : 'later'; },
    get fileSuffix() { step('suffix'); return ++suffixes === 1 ? 'txt' : 'fallback'; },
  } : null;
  const options = {get fileFormKey() { step('form key'); return key; }};
  const types = {get get() {
    step('lookup type');
    return function (suffix) { assert.equal(this, types); step(`lookup:${suffix}`); return mime; };
  }};
  const prefix = {[Symbol.toPrimitive]() { step('coerce prefix'); return 'file//'; }};
  try {
    const result = run(file, options, types, prefix);
    assert.deepEqual(Object.keys(result), ['0']);
    return {steps, element: Object.getOwnPropertyDescriptors(result[0])};
  } catch (error) {
    assert.equal(error, failure);
    return {steps, failed: true};
  }
}

try {
  const run = recovered();
  for (const hasFile of [false, true]) for (const key of [null, '', 'fileKey']) {
    for (const mime of [undefined, '', 'text/plain']) for (let failure = 0; failure <= 9; ++failure) {
      const args = [hasFile, key, mime, failure];
      assert.deepEqual(observe(run, ...args), observe(original, ...args), JSON.stringify(args));
    }
  }
} finally {
  rmSync(work, {recursive: true, force: true});
}
