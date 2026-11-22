import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, compiler] = process.argv.slice(2);
const root = mkdtempSync(join(tmpdir(), 'abcd-mixed-literal-construction-'));
const variants = {
  array: '[mark(0)]',
  object: '{own: mark(0)}',
  nested: '[{own: mark(0)}, [mark(1)]]',
  called: 'service.wrap([mark(0), mark(1)])',
};

function trace(run, choose, fault) {
  const events = [];
  const sentinel = new RangeError('sentinel');
  const first = {};
  const second = {};
  const mark = index => event('mark ' + index, index === 0 ? first : second);
  const event = (name, value) => {
    events.push(name);
    if (name === fault) throw sentinel;
    return value;
  };
  function describe(value) {
    if (value === first) return 'first identity';
    if (value === second) return 'second identity';
    if (value === null || typeof value !== 'object') return value;
    return [Array.isArray(value), Reflect.ownKeys(value).map(key => {
      const {value: property, writable, enumerable, configurable} = Object.getOwnPropertyDescriptor(value, key);
      return [key, describe(property), writable, enumerable, configurable];
    })];
  }
  const service = {
    get wrap() { return event('get wrap', function (value) {
      events.push(['wrap receiver', this === service]);
      return event('wrap', value);
    }); },
  };
  const sink = {
    get send() { return event('get send', function (value) {
      events.push(['send receiver', this === sink]);
      return event('send', value);
    }); },
    fail(error) { events.push(['catch', this === sink, error === sentinel]); return error; },
  };
  const previous = Object.getOwnPropertyDescriptor(Object.prototype, 'own');
  Object.defineProperty(Object.prototype, 'own', {configurable: true, set() { events.push('inherited setter'); }});
  try {
    const result = run(sink, service, choose, () => event('left', first), () => event('right', second), mark);
    events.push(['result', result === sentinel ? 'sentinel' : describe(result)]);
  } finally {
    if (previous) Object.defineProperty(Object.prototype, 'own', previous);
    else delete Object.prototype.own;
  }
  return events;
}

try {
  let cases = 0;
  for (const [name, details] of Object.entries(variants)) {
    const source = `export function run(sink, service, choose, left, right, mark) {
      try {
        return sink.send({items: [{label: choose ? left() : right(), details: ${details}}]});
      } catch (error) {
        return sink.fail(error);
      }
    }`;
    const expected = (await import('data:text/javascript,' + encodeURIComponent(source))).run;
    const input = join(root, name + '.js');
    writeFileSync(input, source);
    for (const optimization of [0, 2]) {
      const output = join(root, `${name}-O${optimization}`);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--target-api-version=12',
        `--opt-level=${optimization}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--value-source']);
      const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = manifest.records.find(entry => entry.source_status !== 2);
      assert.ok(record?.source_complete, `${name}/O${optimization} ${JSON.stringify(record?.source_failure)}`);
      const actual = (await import(pathToFileURL(join(output, record.source)))).run;
      for (const choose of [false, true])
        for (const fault of [null, 'get send', 'left', 'right', 'mark 0', 'mark 1', 'get wrap', 'wrap', 'send']) {
          assert.deepEqual(trace(actual, choose, fault), trace(expected, choose, fault),
            `${name}/O${optimization}/${choose}/${fault}`);
          cases++;
        }
    }
  }
  console.log(JSON.stringify({cases}));
} finally {
  rmSync(root, {recursive: true, force: true});
}
