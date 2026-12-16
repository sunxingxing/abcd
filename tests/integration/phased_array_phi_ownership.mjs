// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import { execFileSync } from 'node:child_process';
import { mkdtempSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';

const [engine, compiler] = process.argv.slice(2);
const load = async text => (await import('data:text/javascript;base64,' + Buffer.from(text).toString('base64'))).collect;
const variants = {
  independentPhi: `
    const prior = input.flag ? input.left : input.right;
    return [input.a ?? "", prior ?? "", input.b ?? ""].join(",");`,
  twoArrays: `
    const first = input.flag ? input.left : input.right;
    const list = [input.a ?? "", first ?? "", input.b ?? ""];
    host.observe(list);
    const second = input.flag ? input.right : input.left;
    return [input.c ?? "", second ?? "", input.d ?? ""].join(",");`,
  priorSelection: `
    const prior = (input.flag ? input.left : input.right) ?? "";
    return [input.a ?? "", prior, input.b ?? ""].join(",");`,
};

const stagedSource = (element, construct) => `export async function collect(service, consume, fallback) {
  let stage = 1;
  try {
    const item = await service.read();
    stage = 2;
    const result = ["duration", ${element}];
    stage = 3;
    return ${construct ? 'new ' : ''}consume(result);
  } catch (error) { return [stage, error]; }
}`;

async function observeStaged(collect, failure, value, absent, construct) {
  const token = {}, fallback = {}, result = {};
  let trace = '', elements;
  const event = (name, value) => {
    trace += `${name};`;
    if (failure === name) throw token;
    return value;
  };
  const item = absent ? null : { get getDuration() {
    return event('getter', function () {
      assert.equal(this, item);
      return event('call', value);
    });
  } };
  const service = { read() {
    assert.equal(this, service);
    return event('read', failure === 'await' ? Promise.reject(token) : Promise.resolve(item));
  } };
  const consume = function (array) {
    assert.equal(new.target, construct ? consume : undefined);
    assert.deepEqual(Reflect.ownKeys(array), ['0', '1', 'length']);
    assert.equal(array[0], 'duration');
    const entry = Object.getOwnPropertyDescriptor(array, '1');
    assert.deepEqual(entry, { value: array[1], writable: true, enumerable: true, configurable: true });
    elements = [array[0], array[1] === fallback ? 'fallback' : array[1]];
    return event('consume', result);
  };
  const outcome = await collect(service, consume, fallback);
  if (outcome === result) return { trace, elements };
  assert.equal(outcome[1], token);
  return { trace, elements, stage: outcome[0] };
}

const nestedSource = (wrapper, dynamic) => `export async function collect(service, report, data, fallback, wrap) {
  let stage = 1;
  try {
    const item = await service.read();
    stage = ${dynamic ? 'data.snapshot()' : '2'};
    return report.send(fallback, 0, ${wrapper}[["type", data.name],
      ["duration", item === null ? fallback : item.getDuration()]]${wrapper ? ')' : ''});
  } catch (error) { return [stage, error]; }
}`;

async function observeNested(collect, wrapper, failure, absent, value) {
  const token = {}, fallback = {}, captured = {}, done = {}, snapshot = {};
  let trace = '', elements;
  const event = (name, result) => {
    trace += `${name};`;
    if (name === failure) throw token;
    return result;
  };
  const item = absent ? null : { get getDuration() {
    return event('duration.get', function () {
      assert.equal(this, item);
      return event('duration.call', value);
    });
  } };
  const service = { read() {
    assert.equal(this, service);
    return event('read', failure === 'await' ? Promise.reject(token) : Promise.resolve(item));
  } };
  const data = {
    get name() { return event('name.get', 'name'); },
    get snapshot() { return event('snapshot.get', function () {
      assert.equal(this, data);
      return event('snapshot.call', snapshot);
    }); },
  };
  const read = array => {
    assert.deepEqual(Reflect.ownKeys(array), ['0', '1', 'length']);
    elements = array.map(entry => {
      assert.deepEqual(Reflect.ownKeys(entry), ['0', '1', 'length']);
      assert.deepEqual(Object.getOwnPropertyDescriptor(entry, '1'),
        { value: entry[1], writable: true, enumerable: true, configurable: true });
      return [entry[0], entry[1] === fallback ? 'fallback' : entry[1]];
    });
  };
  function wrap(array) {
    assert.equal(new.target, wrapper === 'new wrap(' ? wrap : undefined);
    read(array);
    return event('wrap', captured);
  }
  const report = { get send() {
    return event('send.get', function (first, second, last) {
      assert.equal(this, report);
      assert.equal(first, fallback);
      assert.equal(second, 0);
      if (wrapper) assert.equal(last, captured);
      else read(last);
      return event('send.call', done);
    });
  } };
  const outcome = await collect(service, report, data, fallback, wrap);
  if (outcome === done) return { trace, elements };
  assert.equal(outcome[1], token);
  return { trace, elements, stage: outcome[0] === snapshot ? 'snapshot' : outcome[0] };
}

async function observeStatementArm(collect, flag, status, failure) {
  const trace = [], token = {};
  const event = (label, value) => {
    trace.push(label);
    if (label === failure) throw token;
    return value;
  };
  const input = {
    get flag() { return event('flag', flag); },
    get a() { return event('a', 1); },
    get b() { return event('b', 2); },
    get work() {
      return event('work.get', function (array) {
        assert.equal(this, input);
        trace.push([...array]);
        return event('work.call', status);
      });
    },
    get output() {
      return event('output.get', function (value) {
        assert.equal(this, input);
        trace.push(value);
        return event('output.call');
      });
    },
  };
  try {
    return { trace, value: await collect(input) };
  } catch (error) {
    assert.equal(error, token);
    return { trace, failure };
  }
}

function observe(collect, flag, left, failure, hostile) {
  let trace = '', exposed, setterHits = 0;
  const token = {};
  const event = name => {
    trace += name + ';';
    if (name === failure) throw token;
  };
  const input = {
    get flag() { event('flag'); return flag; },
    get left() { event('left'); return left; },
    get right() { event('right'); return null; },
    get a() { event('a'); return undefined; },
    get b() { event('b'); return 0; },
    get c() { event('c'); return { toString() { event('convert'); return 'value'; } }; },
    get d() { event('d'); return false; },
  };
  const host = {
    observe(value) { assert.equal(this, host); exposed = value; event('observe'); },
    fail(error) { assert.equal(this, host); assert.equal(error, token); event('catch'); return token; },
  };
  if (hostile) Object.defineProperty(Array.prototype, '0', {
    configurable: true, set() { ++setterHits; throw token; },
  });
  let result;
  try { result = collect(input, host); }
  finally { if (hostile) delete Array.prototype[0]; }
  assert.equal(setterHits, 0);
  return { trace, result: result === token ? 'caught' : result,
    exposed: exposed && Object.getOwnPropertyDescriptors(exposed) };
}

const work = mkdtempSync(join(tmpdir(), 'abcd-array-phi-ownership-'));
async function recover(name, source, api, level) {
  const input = join(work, name + '.js');
  const output = join(work, `${name}-${api}-${level}`);
  const abc = output + '.abc';
  writeFileSync(input, source);
  execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', `--record-name=${name}`,
    `--target-api-version=${api}`, `--opt-level=${level}`, `--output=${abc}`, input]);
  execFileSync(engine, [abc, output, '--debug-artifacts', '--workers', '8']);
  const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
  if (api === 9 || api === 10) assert.deepEqual(manifest.abc_version, [9, 0, 0, 0]);
  if (api === 11) assert.deepEqual(manifest.abc_version, [11, 0, 2, 0]);
  const record = manifest.records.find(item => item.source_status !== 2);
  assert.equal(record.source_status, 0, JSON.stringify(record.source_failure));
  return load(readFileSync(join(output, record.source), 'utf8'));
}

try {
  let cases = 0;
  for (const [name, body] of Object.entries(variants)) {
    const source = `export function collect(input, host) {
      try {${body}} catch (error) { return host.fail(error); }
    }`;
    const original = await load(source);
    for (const api of [9, 10, 11, 13, 18, 24]) for (const level of [0, 1, 2]) {
      const recovered = await recover(name, source, api, level);
      const failures = [undefined, 'flag', 'left', 'right', 'a', 'b', 'observe', 'c', 'd', 'convert'];
      for (const flag of [false, true]) for (const left of [undefined, null, false, 0, 'left']) {
        for (const failure of failures) for (const hostile of [false, true]) {
          assert.deepEqual(observe(recovered, flag, left, failure, hostile),
            observe(original, flag, left, failure, hostile),
            JSON.stringify({ name, api, level, flag, left, failure, hostile }));
          cases++;
        }
      }
    }
  }
  console.log(`${cases} array field comparisons preserve construction order, own definitions and exceptions`);
  let staged = 0;
  for (const [name, element, level] of [
    ['conditional-o0', 'item === null ? fallback : item.getDuration()', 0],
    ['conditional-o2', 'item === null ? fallback : item.getDuration()', 2],
    ['nullish', 'item?.getDuration() ?? fallback', 2],
    ['logical-or', 'item?.getDuration() || fallback', 2],
  ]) for (const construct of [false, true]) {
    const source = stagedSource(element, construct);
    const original = await load(source);
    const recovered = await recover(`buffered-${name}-${construct}`, source, 18, level);
    for (const failure of [undefined, 'read', 'await', 'getter', 'call', 'consume']) {
      for (const absent of [false, true]) for (const value of [undefined, null, 0, 5]) {
        assert.deepEqual(await observeStaged(recovered, failure, value, absent, construct),
          await observeStaged(original, failure, value, absent, construct),
          JSON.stringify({ name, construct, failure, absent, value }));
        ++staged;
      }
    }
  }
  console.log(`${staged} buffered array comparisons preserve own writes and catch snapshots`);
  let nested = 0;
  for (const level of [0, 1, 2]) for (const [name, wrapper] of [
    ['direct', ''], ['call', 'wrap('], ['construct', 'new wrap('],
  ]) for (const dynamic of [false, true]) {
    const source = nestedSource(wrapper, dynamic);
    const original = await load(source);
    const recovered = await recover(`nested-${name}-${dynamic}`, source, 18, level);
    const failures = [undefined, 'read', 'await', 'send.get', 'name.get',
      'duration.get', 'duration.call', 'wrap', 'send.call'];
    if (dynamic) failures.push('snapshot.get', 'snapshot.call');
    for (const failure of failures) {
      for (const absent of [false, true]) for (const value of [undefined, 0, 5]) {
        assert.deepEqual(await observeNested(recovered, wrapper, failure, absent, value),
          await observeNested(original, wrapper, failure, absent, value),
          JSON.stringify({ name, level, dynamic, failure, absent, value }));
        ++nested;
      }
    }
  }
  console.log(`${nested} nested argument comparisons preserve reference and invocation catch snapshots`);
  let statementArms = 0;
  for (const awaited of ['', 'await ']) for (const elements of ['input.a', 'input.a, input.b', '1, 2']) {
    const source = `export async function collect(input) {
      let result = 0;
      if (input.flag) {
        const status = ${awaited}input.work([${elements}]);
        if (status !== 0) result = 1;
      }
      input.output(result);
    }`;
    const original = await load(source);
    for (const level of [0, 1, 2]) {
      const name = `statement-arm-${Boolean(awaited)}-${elements.replaceAll(/\W/g, '')}`;
      const recovered = await recover(name, source, 18, level);
      for (const flag of [true, false]) for (const status of [0, 1, null, '0']) {
        for (const failure of [undefined, 'flag', 'work.get', 'a', 'b', 'work.call', 'output.get', 'output.call']) {
          assert.deepEqual(await observeStatementArm(recovered, flag, status, failure),
            await observeStatementArm(original, flag, status, failure), `${name}/O${level}/${flag}/${status}/${failure}`);
          statementArms++;
        }
      }
    }
  }
  console.log(`${statementArms} async statement-arm comparisons preserve lazy effects and the final member call`);
} finally {
  rmSync(work, { recursive: true, force: true });
}
