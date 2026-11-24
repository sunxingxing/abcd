import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, sample] = process.argv.slice(2);
const directory = mkdtempSync(join(tmpdir(), 'abcd-feature-info-'));
try {
  const entities = join(directory, 'entities');
  const output = join(directory, 'output');
  writeFileSync(entities, '9728175\n9765072\n');
  execFileSync(engine, [sample, output, '--value-source', '--entities', entities]);
  const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
  assert.equal(manifest.sha256, 'd22cdea75382a934a3c6a8b80ba5c6d9910dc4d7814e55d305902d28721bb242');
  const [record, formatter] = manifest.records;
  assert.equal(record.entity, 9728175);
  assert.equal(record.source_complete, true, JSON.stringify(record.source_failure));
  const {positions} = JSON.parse(readFileSync(join(output, record.method_positions), 'utf8'));
  for (const method of [9729168, 9728762]) assert.ok(positions.some(position => position.method === method));

  const emitted = join(directory, 'feature.mjs');
  const source = readFileSync(join(output, record.source), 'utf8');
  writeFileSync(emitted, `
const AIXFeatureManager = {}, AIXFormatter = {};
const AIXLogger = {info() {}};
const DENSE_FEATURE_SEPARATOR = '^';
const SPARSE_FEATURE_GROUP_SEPARATOR = ':';
const SPARSE_FEATURE_SEPARATOR = ',';
export {AIXLogger};
` + source.replace(/^import .*;$/gm, ''));
  const {AIXFeatureInfo, AIXLogger} = await import(pathToFileURL(emitted));
  AIXFeatureInfo.infoWithDictionary = value => value * 2;
  assert.deepEqual(AIXFeatureInfo.featureInfoArrayFromDataArray([1, 2]), [2, 4]);
  const decode = Error('decode');
  const log = Error('log');
  for (const logThrows of [false, true]) {
    const events = [];
    AIXFeatureInfo.infoWithDictionary = function () {
      assert.equal(this, AIXFeatureInfo);
      events.push('decode');
      throw decode;
    };
    AIXLogger.info = () => {
      events.push('log');
      if (logThrows) throw log;
    };
    const input = {length: 1, [Symbol.iterator]() {
      return {
        next() { events.push('next'); return {value: 1, done: false}; },
        return() { events.push('close'); return {}; },
      };
    }};
    const convert = () => AIXFeatureInfo.featureInfoArrayFromDataArray(input);
    if (logThrows) assert.throws(convert, error => error === log);
    else assert.deepEqual(convert(), []);
    assert.deepEqual(events, ['next', 'decode', 'close', 'log']);
  }
  assert.equal(AIXFeatureInfo.prototype.formatted.call({dataType: 0,
    feature_grouping_info: new Map([['sparse_group', 'group']]), feature_column_data: [1, 2]}), '1:group,2:group');
  assert.equal(AIXFeatureInfo.prototype.formatted.call({dataType: 1,
    extra_info: new Map([['max_limit', '4']]), feature_column_data: [1, 2], placeHolder: () => ''}), '1,2,0,0');

  assert.equal(formatter.entity, 9765072);
  assert.equal(formatter.source_complete, true, JSON.stringify(formatter.source_failure));
  const formatterPositions = JSON.parse(readFileSync(join(output, formatter.method_positions), 'utf8')).positions;
  assert.ok(formatterPositions.some(position => position.method === 9765597));
  const formatterModule = join(directory, 'formatter.mjs');
  const formatterSource = readFileSync(join(output, formatter.source), 'utf8');
  writeFileSync(formatterModule, 'export const AIXLogger = {};\n' + formatterSource.replace(/^import .*;$/gm, ''));
  const {AIXFormatter: klass, AIXLogger: formatterLogger} = await import(pathToFileURL(formatterModule));
  const rangeDescriptor = Object.getOwnPropertyDescriptor(klass, 'isRangeValidForString');
  const match = String.prototype.match;
  for (const fault of ['none', 'member', 'argument', 'invoke']) {
    const events = [];
    const marker = Error('injected');
    let lengthReads = 0;
    const visit = name => {
      events.push(name);
      if (fault === name) throw marker;
    };
    formatterLogger.info = () => visit('info');
    formatterLogger.error = (tag, message) => events.push([tag, message]);
    Object.defineProperty(klass, 'isRangeValidForString', {configurable: true, get() {
      visit('member');
      return function(range, text) {
        events.push([this === klass, range.location, range.length, text]);
        visit('invoke');
        return rangeDescriptor.value.call(this, range, text);
      };
    }});
    String.prototype.match = function(regex) {
      if (regex.source !== '_([^.]*)') return match.call(this, regex);
      if (!this.includes('_')) return null;
      return {index: 1, 0: {get length() {
        visit(++lengthReads === 1 ? 'log-length' : 'argument');
        return 2;
      }}};
    };
    try {
      assert.equal(klass.normalizedSpm('abc.b_x.e'), fault === 'none' ? 'abc.b_N.N' : 'abc.N');
    } finally {
      String.prototype.match = match;
      Object.defineProperty(klass, 'isRangeValidForString', rangeDescriptor);
    }
    const expected = ['log-length', 'info', 'member'];
    if (fault !== 'member') expected.push('argument');
    if (fault === 'none' || fault === 'invoke') expected.push([true, 1, 2, 'b_x'], 'invoke');
    if (fault !== 'none') expected.push(['AIXFormatter', 'normalizedSpm error, error name:Errorreason:injected']);
    assert.deepEqual(events, expected);
  }
} finally {
  rmSync(directory, {recursive: true, force: true});
}
