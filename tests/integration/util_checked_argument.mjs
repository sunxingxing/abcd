import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const [engine, sample, build] = process.argv.slice(2);
const entity = 10859595;
const method = 10860747;
const directory = mkdtempSync(join(build, 'util-checked-argument-'));

function recover() {
  const ids = join(directory, 'entities.txt');
  const output = join(directory, 'record');
  writeFileSync(ids, `${entity}\n`);
  execFileSync(engine, [sample, output, '--workers', '8', '--debug-artifacts', '--entities', ids]);
  const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
  assert.equal(manifest.sha256, 'bde49e4513fc69460791758be353fea315acf669dcf798197b828078ba708c22');
  const [record] = manifest.records;
  assert.equal(manifest.records.length, 1);
  assert.equal(record.entity, entity);
  assert.equal(record.source_complete, true, JSON.stringify(record.source_failure));

  const file = join(output, record.source);
  execFileSync(process.execPath, ['--check', file]);
  const text = readFileSync(file);
  const {positions} = JSON.parse(readFileSync(join(output, record.method_positions), 'utf8'));
  function site(pc) {
    const rows = positions.filter(row => row.method === method && row.pc === pc && row.origin_kind === 'instruction');
    assert.equal(rows.length, 1, `PC ${pc}`);
    const {begin, end} = rows[0];
    assert.ok(begin[0] < end[0], `PC ${pc}`);
    return {begin: begin[0], end: end[0]};
  }
  const slice = ({begin, end}) => text.subarray(begin, end).toString();
  const property = site(36), read = site(42), guard = site(46), label = site(50);
  const optional = site(74), call = site(89);
  assert.deepEqual(read, guard);
  assert.equal(call.begin, property.begin);
  assert.ok(property.end < read.begin && read.end < label.begin && label.end < optional.begin && optional.end < call.end);
  const capture = slice(read);
  const argument = /^([\w$]+)\?\.length$/.exec(slice(optional))?.[1];
  assert.match(capture, /^[\w$]+$/);
  assert.ok(argument);

  return new Function('Logger', argument, 'value', 'initialized', 'caught', `
    function invoke() {
      try { return ${slice(call)}; }
      catch (error) { return caught(error); }
    }
    if (!initialized) return invoke;
    let ${capture} = value;
    return invoke;
  `);
}

// PC 36 fetches the member before the captured binding is checked, and the
// optional projection comes after the check. PC 89 invokes the saved value.
function reference(logger, input, value, initialized, caught) {
  function invoke() {
    try {
      const callee = logger.info;
      const tag = capture;
      const length = input == null ? undefined : input.length;
      return Reflect.apply(callee, logger, [tag, 'deleteAlbumBatch run', length]);
    } catch (error) {
      return caught(error);
    }
  }
  if (!initialized) return invoke;
  let capture = value;
  return invoke;
}

function trace(make, shape, initialized, fault, replace) {
  const events = [];
  const failure = new Error(fault);
  const capture = {};
  const event = name => {
    events.push(name);
    if (fault === name) throw failure;
  };
  const logger = {get info() {
    event('member');
    if (fault === 'noncallable') return 0;
    return function(tag, label, length) {
      assert.equal(this, logger);
      assert.equal(tag, capture);
      assert.equal(label, 'deleteAlbumBatch run');
      event('call');
      return length;
    };
  }};
  const item = {get length() {
    event('length');
    if (replace) Object.defineProperty(logger, 'info', {value() { assert.fail('late member lookup'); }});
    return 7;
  }};
  const input = shape === 'object' ? item : shape === 'null' ? null : undefined;
  const caught = error => {
    events.push(error === failure ? 'caught injected exception' : error.name);
    return 'caught';
  };
  return {result: make(logger, input, capture, initialized, caught)(), events};
}

try {
  const actual = recover();
  let comparisons = 0;
  for (const shape of ['object', 'null', 'undefined']) for (const initialized of [false, true]) {
    for (const fault of ['', 'member', 'length', 'call', 'noncallable']) for (const replace of [false, true]) {
      assert.deepEqual(trace(actual, shape, initialized, fault, replace),
        trace(reference, shape, initialized, fault, replace), `${shape}/${initialized}/${fault}/${replace}`);
      ++comparisons;
    }
  }
  console.log(JSON.stringify({comparisons}));
} finally {
  rmSync(directory, {recursive: true, force: true});
}
