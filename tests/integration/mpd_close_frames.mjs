import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const [engine, sample] = process.argv.slice(2);
const work = mkdtempSync(join(process.cwd(), 'abcd-mpd-frame-'));
const entity = 8897683;
const method = 8897896;

function runCase(updateMpd, logger, failure, isDefault) {
  const thrown = {failure};
  const keys = [];
  const callbacks = [];
  logger.error = key => keys.push(key);
  const first = {type: 16, streamName: 'fhd', codec: 'hevc', isDefault};
  const second = {type: 11, streamName: 'hd', codec: 'hevc'};
  const representation = [first, second];
  const group = {representation};
  const stock = {adaptationSet: [group]};
  const iteratorKey = Symbol.iterator;
  const originalIterator = Array.prototype[iteratorKey];
  const originalParse = JSON.parse;
  let closes = 0;
  if (failure === 'next' || failure === 'done') {
    stock.adaptationSet = {length: 1, [iteratorKey]() { return this; }, next() {
      if (failure === 'next') throw thrown;
      return {get done() { throw thrown; }};
    }};
  } else {
    Array.prototype[iteratorKey] = function() {
      if (this === representation || this.length !== 2 || this[0] !== first || this[1] !== second) {
        return Reflect.apply(originalIterator, this, []);
      }
      return {
        next() { return {done: false, value: first}; },
        get return() {
          ++closes;
          if (failure === 'getter') throw thrown;
          return () => {
            if (failure === 'call') throw thrown;
            return 7;
          };
        },
      };
    };
  }
  JSON.parse = () => stock;
  let result;
  try {
    result = updateMpd('input', null, null, (...args) => callbacks.push(args));
  } finally {
    JSON.parse = originalParse;
    Array.prototype[iteratorKey] = originalIterator;
  }
  assert.equal(result, null);
  assert.deepEqual(callbacks, [[null, null, null]]);
  assert.equal(keys.length, 1);
  return {key: keys[0], closes};
}

try {
  const ids = join(work, 'entities.txt');
  writeFileSync(ids, `${entity}\n`);
  const output = join(work, 'export');
  execFileSync(engine, [sample, output, '--workers', '8', '--entities', ids, '--debug-artifacts']);
  const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
  const [record] = records;
  assert.equal(records.length, 1);
  assert.equal(record.entity, entity);
  assert.equal(record.source_complete, true, JSON.stringify(record.source_omitted_members));
  const path = join(output, record.source);
  execFileSync(process.execPath, ['--check', path]);
  const source = readFileSync(path, 'utf8');
  // The tested static method uses only the application logger. Other imports
  // belong to members that this isolated behavior check does not call.
  const body = source.split('\n').filter(line => !line.startsWith('import ') && !line.startsWith('export ')).join('\n');
  const logger = {debug() {}, warn() {}, error() {}};
  const manager = Function('PlayerLogger', `"use strict"; ${body}\nreturn JDMpdManager;`)(logger);
  const update = manager.updateMpd.bind(manager);
  for (const phase of ['next', 'done']) {
    assert.deepEqual(runCase(update, logger, phase, false), {key: '[JDMpdManager]', closes: 0});
  }
  for (const result of ['getter', 'call', 'primitive']) {
    for (const isDefault of [true, false]) {
      assert.deepEqual(runCase(update, logger, result, isDefault), {key: manager, closes: 1});
    }
  }
  const {positions} = JSON.parse(readFileSync(join(output, record.method_positions), 'utf8'));
  assert.ok(positions.some(at => at.method === method && at.pc === 8410 && at.begin[0] < at.end[0]));
} finally {
  rmSync(work, {recursive: true, force: true});
}
