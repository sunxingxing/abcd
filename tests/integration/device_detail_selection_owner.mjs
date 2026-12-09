import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const [engine, sample, build] = process.argv.slice(2);
const work = mkdtempSync(join(build, 'device-detail-selection-owner-'));
const recordEntity = 2460638;
const method = 2461348;

function recovered() {
  const selection = join(work, 'records.txt');
  const output = join(work, 'output');
  writeFileSync(selection, `${recordEntity}\n`);
  execFileSync(engine, [sample, output, '--workers', '8', '--debug-artifacts', '--entities', selection]);
  const {records: [record]} = JSON.parse(readFileSync(join(output, 'manifest.json')));
  assert.equal(record.entity, recordEntity);
  assert.equal(record.source_complete, true, JSON.stringify(record.source_failure));
  const path = join(output, record.source);
  execFileSync(process.execPath, ['--check', path]);
  const source = readFileSync(path);
  const positionFile = record.source.replace(/^sources\//, 'positions/').replace(/\.mjs$/, '.method-positions.json');
  const {positions} = JSON.parse(readFileSync(join(output, positionFile)));
  const at = pc => {
    const rows = positions.filter(row => row.method === method && row.pc === pc && row.origin_kind === 'instruction');
    assert.equal(rows.length, 1, `method ${method}, PC ${pc}`);
    const site = rows[0];
    return source.subarray(site.begin[0], site.end[0]).toString();
  };
  const outer = at(327);
  const inner = at(438);
  let comparison = outer;
  let prefix = '';
  let saved;
  if (/^[\w$]+$/.test(outer)) {
    // The outer test can read a predicate saved by a preceding guarded call.
    // Execute the published guard and assignment, including their effects.
    saved = outer;
    comparison = at(202);
    const guard = at(210);
    const condition = /^if \(([\w$]+)\) \{\s*([\w$]+) = /.exec(guard);
    assert.deepEqual(condition?.slice(1), [saved, saved], guard);
    assert.ok(guard.includes(at(319)), guard);
    prefix = `let ${saved} = ${comparison};\n${guard}\n`;
  }
  const roots = /^([\w$]+) !== ([\w$]+)(?:$| && )/.exec(comparison);
  assert.ok(roots, comparison);
  const code = `${prefix}return Boolean((${outer}) && (${inner}));`;
  const receivers = [...new Set(Array.from(code.matchAll(/([\w$]+)\.deviceEntity/g), match => match[1]))];
  const writes = [...new Set(Array.from(code.matchAll(/([\w$]+) = /g), match => match[1]))]
    .filter(name => name !== saved);
  assert.ok(receivers.length > 0);
  const locals = writes.length ? `let ${writes.join(', ')};\n` : '';
  const run = new Function('DeviceUtil', 'BleDataManagerFactory', 'String', roots[1], roots[2], ...receivers,
    locals + code);
  return (deviceUtil, manager, toString, previous, on, device) =>
    run(deviceUtil, manager, toString, previous, on, ...receivers.map(() => device));
}

// The original decisions observe two separate property chains. The outer
// comparison and the device test can suppress every effect of the inner test.
function original(deviceUtil, manager, toString, previous, on, device) {
  return Boolean(previous !== on &&
    deviceUtil.isBleDevice(toString(device.deviceEntity?.devInfo?.protType) ?? '') &&
    manager.isBleDataManager(device.deviceEntity?.devInfo?.prodId ?? ''));
}

function observe(run, equal, accepted, firstShape, secondShape, convertToNull, fault) {
  const events = [];
  const thrown = {};
  const step = (...event) => {
    events.push(event);
    if (event[0] === fault) throw thrown;
  };
  let reads = 0;
  const value = (shape, key, field) => {
    if (shape === 'no entity') return undefined;
    return {get devInfo() {
      step('devInfo', key);
      return shape === 'no info' ? null : {get [key]() { step(key); return field; }};
    }};
  };
  const device = {get deviceEntity() {
    step('entity', ++reads);
    return reads === 1 ? value(firstShape, 'protType', 7) : value(secondShape, 'prodId', 'id');
  }};
  const deviceUtil = {get isBleDevice() {
    step('lookup device');
    return function (arg) { step('device test', this === deviceUtil, arg); return accepted; };
  }};
  const manager = {get isBleDataManager() {
    step('lookup manager');
    return function (arg) { step('manager test', this === manager, arg); return !!arg; };
  }};
  const toString = value => { step('convert', value); return convertToNull ? null : String(value); };
  try {
    events.push(['result', run(deviceUtil, manager, toString, 1, equal ? 1 : 2, device)]);
  } catch (error) {
    assert.equal(error, thrown);
    events.push(['throw']);
  }
  return events;
}

try {
  const candidate = recovered();
  const shapes = ['value', 'no entity', 'no info'];
  const faults = [null, 'lookup device', 'entity', 'devInfo', 'protType', 'convert',
    'device test', 'lookup manager', 'prodId', 'manager test'];
  for (const equal of [false, true]) for (const accepted of [false, true]) {
    for (const first of shapes) for (const second of shapes) {
      for (const convertToNull of [false, true]) for (const fault of faults) {
        const args = [equal, accepted, first, second, convertToNull, fault];
        assert.deepEqual(observe(candidate, ...args), observe(original, ...args), JSON.stringify(args));
      }
    }
  }
} finally {
  rmSync(work, {recursive: true, force: true});
}
