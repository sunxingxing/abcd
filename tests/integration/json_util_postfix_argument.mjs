import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const [engine, sample, build] = process.argv.slice(2);
const work = mkdtempSync(join(build, 'json-util-postfix-argument-'));
const entity = 201812;
const method = 202513;

function recover() {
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
  const {positions} = JSON.parse(readFileSync(join(output, record.method_positions)));
  const position = pc => {
    const matches = positions.filter(row => row.method === method && row.pc === pc &&
      row.origin_kind === 'instruction');
    assert.equal(matches.length, 1, `PC ${pc}`);
    return matches[0];
  };
  const contains = (outer, inner) => outer.begin[0] <= inner.begin[0] && inner.end[0] <= outer.end[0];
  for (const [read, conversion, update, call] of [
    [1168, 1195, 1199, 1228],
    [1401, 1428, 1432, 1457],
    [1472, 1486, 1490, 1511],
  ]) {
    assert.equal(position(read).begin[0], position(call).begin[0]);
    assert.ok(contains(position(call), position(conversion)));
    assert.ok(contains(position(call), position(update)));
    assert.ok(position(conversion).end[0] < position(update).begin[0]);
  }

  // Execute the last call and its exact emitted argument with dependencies
  // provided explicitly. The surrounding module uses native file services.
  const call = position(1511);
  const expression = source.subarray(call.begin[0], call.end[0]).toString();
  const head = /^([\w$]+)\.pushInfoToJsonFile\(([^,]+), ([^,]+), ([^,]+), ([^,]+), ([\w$]+) !==/.exec(expression);
  assert.ok(head, expression);
  const [, receiver, ...parameters] = head;
  const scratch = [...new Set([...expression.matchAll(/([\w$]+) = /g)].map(match => match[1]))]
    .filter(name => !parameters.includes(name));
  return new Function(receiver, ...parameters,
    `${scratch.map(name => `let ${name};`).join('\n')}\nreturn ${expression};`);
}

function expected(receiver, a, b, c, d, depth) {
  return receiver.pushInfoToJsonFile(a, b, c, d, depth !== undefined ? depth++ : 0);
}

function observe(run, kind, fault) {
  const events = [];
  const failure = {fault};
  const step = (name, value) => {
    events.push([name, value]);
    if (name === fault) throw failure;
  };
  const alternate = () => { throw new Error('property was read again'); };
  const subject = {
    get pushInfoToJsonFile() {
      step('getter');
      return function (...args) {
        assert.equal(this, subject);
        step('invoke', args);
        return args.at(-1);
      };
    },
  };
  const coercible = {[Symbol.toPrimitive](hint) {
    step('convert', hint);
    Object.defineProperty(subject, 'pushInfoToJsonFile', {value: alternate});
    return -0;
  }};
  const values = {undefined, null: null, zero: -0, number: 13, big: 42n, nan: NaN, object: coercible,
    symbol: Symbol('counter')};
  try {
    return {events, result: run(subject, 1, 2, 3, 4, values[kind])};
  } catch (error) {
    if (error !== failure && !(error instanceof TypeError)) throw error;
    return {events, failure: error === failure ? fault : 'TypeError'};
  }
}

try {
  const recovered = recover();
  for (const kind of ['undefined', 'null', 'zero', 'number', 'big', 'nan', 'object', 'symbol'])
    for (const fault of [null, 'getter', 'convert', 'invoke'])
      assert.deepEqual(observe(recovered, kind, fault), observe(expected, kind, fault), `${kind}/${fault}`);
} finally {
  rmSync(work, {recursive: true, force: true});
}
