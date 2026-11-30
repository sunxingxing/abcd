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
try {
  let cases = 0;
  for (const [member, level] of [[false, 0], [false, 2], [true, 2]]) {
    const name = `literal-${member}-${level}`;
    const input = join(directory, name + '.js');
    const abc = join(directory, name + '.abc');
    const output = join(directory, name);
    const original = source(member);
    writeFileSync(input, original);
    execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', `--record-name=${name}`,
      `--opt-level=${level}`, `--output=${abc}`, input]);
    execFileSync(engine, [abc, output, '--debug-artifacts', '--workers', '1']);
    const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
    const record = manifest.records.find(item => item.source_status !== 2);
    assert.equal(record.source_status, 0, JSON.stringify(record.source_failure));
    const baseline = (await load(original)).request;
    const recovered = (await load(readFileSync(join(output, record.source), 'utf8'))).request;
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
} finally {
  rmSync(directory, { recursive: true, force: true });
}
