import assert from 'node:assert/strict';
import { execFileSync } from 'node:child_process';
import { mkdtempSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';

const [engine, compiler] = process.argv.slice(2);
const load = text => import('data:text/javascript;base64,' + Buffer.from(text).toString('base64'));
const source = member => `export async function request(service, context, now, parse, report) {
  const start = now();
  await service.request();
  const delay = now() - start;
  const result = service.getResponse();
  const data = {
    context,
    delay,
    message: "id: " + service?.getId() + ";active:" + service?.isActive() + "",
  };
  data.code = parse(service.getCode());
  ${member ? 'report.log(result?.description ?? "", data)' : 'report(result, data)'};
  return result;
}`;
const successiveLiteralSource = member => `export async function go(service, report, settings, sink) {
  try {
    const item = await service.read();
    ${member ? 'report.other({a: settings.code, b: item?.info, c: settings.detail})' :
      'sink({a: settings.code, b: settings.detail, c: item?.info})'};
    report.log(item, {
      a: settings.code, b: item?.info, c: settings.detail,
      message: "x" + item?.first + item?.second + item?.third,
    }, service);
    return item;
  } catch (error) { return error; }
}`;

async function observeSuccessiveLiterals(go, failure, absent, member) {
  const trace = [];
  const token = {};
  const event = (name, value) => {
    trace.push(name);
    if (failure === name) throw token;
    return value;
  };
  const item = absent ? null : {
    get info() { return event('info', 7); },
    get first() { return event('first', { [Symbol.toPrimitive]() { return event('coerce', '1'); } }); },
    get second() { return event('second', '2'); },
    get third() { return event('third', '3'); },
  };
  const service = { read() {
    assert.equal(this, service);
    return event('read', failure === 'await' ? Promise.reject(token) : Promise.resolve(item));
  } };
  let codes = 0, details = 0;
  const settings = {
    get code() { return event(`code${++codes}`, 13); },
    get detail() { return event(`detail${++details}`, 17); },
  };
  let first, recorded;
  const sink = function (value) {
    assert.equal(this, member ? report : undefined);
    assert.deepEqual(Reflect.ownKeys(value), ['a', 'b', 'c']);
    first = value;
    event('sink');
  };
  const report = {
    get other() { return event('other lookup', sink); },
    get log() { return event('log lookup', function (response, value, original) {
      assert.equal(this, report);
      assert.equal(response, item);
      assert.equal(original, service);
      assert.notEqual(value, first);
      assert.deepEqual(Reflect.ownKeys(value), ['a', 'b', 'c', 'message']);
      assert.deepEqual(Object.getOwnPropertyDescriptor(value, 'c'),
        { value: 17, writable: true, enumerable: true, configurable: true });
      recorded = value;
      event('log');
    }); },
  };
  try {
    const result = await go(service, report, settings, sink);
    assert.ok(result === item || result === token);
    return { trace, first, recorded, completion: result === token ? 'caught' : 'normal' };
  } catch (error) {
    assert.equal(error, token);
    return { trace, first, recorded, completion: 'thrown' };
  }
}

async function observe(request, member, failure, responseKind) {
  const events = [];
  const token = {};
  const context = {};
  const event = name => {
    events.push(name);
    if (failure === name) throw token;
  };
  const response = responseKind === 'absent' ? null : {
    get description() {
      event('description');
      return responseKind === 'nullish' ? undefined : 'reason';
    },
  };
  const method = (name, result) => function() {
    assert.equal(this, service);
    event(name);
    return result;
  };
  const service = {
    request: method('request', Promise.resolve()),
    getResponse: method('response', response),
    get getId() {
      event('getId lookup');
      return method('getId', { [Symbol.toPrimitive]() { event('convert id'); return 17; } });
    },
    get isActive() {
      event('isActive lookup');
      return method('isActive', { [Symbol.toPrimitive]() { event('convert active'); return true; } });
    },
    getCode: method('getCode', 23),
  };
  if (failure === 'await') service.request = function() {
    assert.equal(this, service);
    event('request');
    return Promise.reject(token);
  };
  const now = () => {
    const name = events.length ? 'end time' : 'start time';
    event(name);
    return name === 'start time' ? 100 : 125;
  };
  const parse = code => {
    assert.equal(code, 23);
    event('parse');
    return 42;
  };
  const receive = function(first, data) {
    assert.equal(this, member ? reporter : undefined);
    event('report');
    assert.equal(first, member ? (responseKind === 'present' ? 'reason' : '') : response);
    assert.deepEqual(Reflect.ownKeys(data), ['context', 'delay', 'message', 'code']);
    assert.equal(data.context, context);
    assert.equal(Object.getPrototypeOf(data), Object.prototype);
    assert.deepEqual(Object.getOwnPropertyDescriptor(data, 'code'),
      { value: 42, writable: true, enumerable: true, configurable: true });
    assert.equal(data.delay, 25);
    assert.equal(data.message, 'id: 17;active:true');
  };
  const reporter = member ? { get log() { event('log lookup'); return receive; } } : receive;
  try {
    const result = await request(service, context, now, parse, reporter);
    assert.equal(result, response);
    return { events, thrown: false };
  } catch (error) {
    assert.equal(error, token);
    return { events, thrown: true };
  }
}

const directory = mkdtempSync(join(tmpdir(), 'phased-optional-literal-projection-'));
function recover(name, original, level, compilerOptions = []) {
  const input = join(directory, name + '.js');
  const abc = join(directory, name + '.abc');
  const output = join(directory, name);
  writeFileSync(input, original);
  execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', `--record-name=${name}`,
    `--opt-level=${level}`, `--output=${abc}`, ...compilerOptions, input]);
  execFileSync(engine, [abc, output, '--debug-artifacts', '--workers', '1']);
  const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
  const record = manifest.records.find(item => item.source_status !== 2);
  assert.equal(record.source_status, 0, JSON.stringify(record.source_failure));
  return load(readFileSync(join(output, record.source), 'utf8'));
}

try {
  let cases = 0;
  for (const [member, level] of [[false, 0], [false, 2], [true, 2]]) {
    const name = `literal-${member}-${level}`;
    const original = source(member);
    const baseline = (await load(original)).request;
    const {request: recovered} = await recover(name, original, level);
    const failures = [undefined, 'await', 'start time', 'request', 'end time', 'response',
      'getId lookup', 'getId', 'convert id', 'isActive lookup', 'isActive', 'convert active',
      'getCode', 'parse', 'report', ...(member ? ['log lookup', 'description'] : [])];
    for (const response of ['absent', 'nullish', 'present']) for (const failure of failures) {
      assert.deepEqual(await observe(recovered, member, failure, response),
        await observe(baseline, member, failure, response), JSON.stringify({ member, level, failure, response }));
      cases++;
    }
  }
  console.log(`${cases} staged object comparisons preserve field order, receiver, effects and rejection identity`);
  let checked = 0;
  for (const level of [0, 2]) for (const member of [false, true]) {
    const name = `competing-literal-${level}-${member}`;
    const original = successiveLiteralSource(member);
    const {go: baseline} = await load(original);
    const {go: recovered} = await recover(name, original, level, ['--target-api-version=18']);
    for (const absent of [false, true]) for (const failure of [undefined, 'read', 'await', 'other lookup', 'sink',
      'log lookup', 'info', 'code1', 'code2', 'detail1', 'detail2', 'first', 'coerce', 'second', 'third', 'log']) {
      assert.deepEqual(await observeSuccessiveLiterals(recovered, failure, absent, member),
        await observeSuccessiveLiterals(baseline, failure, absent, member), JSON.stringify({ level, member, failure, absent }));
      ++checked;
    }
  }
  console.log(`${checked} object and argument selection comparisons`);
} finally {
  rmSync(directory, { recursive: true, force: true });
}
