import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const [engine, sample, build] = process.argv.slice(2);
const work = mkdtempSync(join(build, 'share-field-staging-'));
const entity = 4292825;
const method = 4293115;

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
  for (const [lookup, call, field] of [[511, 527, 531], [538, 554, 558]]) {
    assert.equal(at(lookup).begin[0], at(call).begin[0]);
    assert.ok(at(lookup).end[0] < at(call).end[0]);
    assert.ok(at(field).begin[0] < at(call).begin[0] && at(call).end[0] < at(field).end[0]);
  }
  const statement = source.subarray(at(501).begin[0], at(501).end[0]).toString();
  const names = /^const ([\w$]+) = ([\w$]+) \? \(([\w$]+) = ([\w$]+), /.exec(statement);
  assert.ok(names);
  const [, result, options, snapshot, loaded] = names;
  const temporaries = [...new Set(Array.from(statement.matchAll(/([\w$]+) = /g), match => match[1]))]
    .filter(name => name !== result && name !== snapshot);
  return new Function(options, loaded, `
    let ${snapshot} = 'before loading';
    ${temporaries.length ? `let ${temporaries.join(', ')};` : ''}
    try { ${statement} return {settings: ${result}}; }
    catch (error) { return {error, snapshot: ${snapshot}}; }
  `);
}

function original(options, loaded) {
  try {
    return {settings: options ? {
      selectionMode: this.getSelectionMode(options.selectionMode),
      previewMode: this.getPreviewMode(options.previewMode),
    } : {}};
  } catch (error) {
    return {error, snapshot: loaded};
  }
}

function observe(run, present, fault, unset) {
  const events = [];
  const failure = Symbol('original error');
  const loaded = {name: 'loading dialog'};
  const step = event => {
    events.push(event);
    if (event === fault) throw failure;
  };
  const options = {
    get selectionMode() { step('selection'); return 2; },
    get previewMode() { step('preview'); return 3; },
  };
  const receiver = {};
  for (const key of ['SelectionMode', 'PreviewMode']) {
    Object.defineProperty(receiver, 'get' + key, {get() {
      step('lookup ' + key);
      return function (mode) {
        step('call ' + key);
        assert.equal(this, receiver);
        return unset ? undefined : mode + 10;
      };
    }});
  }
  const result = run.call(receiver, present ? options : null, loaded);
  if ('error' in result) {
    assert.equal(result.error, failure);
    assert.equal(result.snapshot, loaded);
    return {events, threw: true};
  }
  return {events, settings: Object.getOwnPropertyDescriptors(result.settings)};
}

try {
  const run = recovered();
  for (const present of [false, true]) for (const unset of [false, true]) {
    for (const fault of [null, 'lookup SelectionMode', 'selection', 'call SelectionMode',
      'lookup PreviewMode', 'preview', 'call PreviewMode']) {
      assert.deepEqual(observe(run, present, fault, unset), observe(original, present, fault, unset));
    }
  }
} finally {
  rmSync(work, {recursive: true, force: true});
}
