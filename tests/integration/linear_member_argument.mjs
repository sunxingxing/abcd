import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const [engine, compiler, buildDirectory] = process.argv.slice(2);
const root = mkdtempSync(join(buildDirectory, 'linear-member-argument-'));
const marker = new Error('observed effect');
const property = '__argument_prefix_fixture__';
const cases = [
  ['nested', 'return sink.send(input.factory((slot = {}, slot[key] = input.value, slot), input));'],
  ['value-call', 'return sink.send(factory((slot = {}, slot[key] = input.value, slot), input));'],
  ['retained', 'return sink.send((slot = input.make(), slot[key] = input.value, slot), input.after());'],
  ['live-after', 'const result = sink.send((slot = input.make(), slot[key] = input.value, slot)); return [result, slot === input.target];'],
  ['discarded', 'return sink.send((input.target[key] = input.value, input.take()));'],
  ['named', 'return sink.send((input.target.' + property + ' = input.value, input.take()));'],
  ['before-callee', 'input.target[key] = input.value; return sink.send(input.take());'],
  ['literal', 'return sink.send({[key]: input.value});'],
  ['multiple', 'return sink.send(input.take(), input.after());'],
  ['shared', 'slot = input.take(); return sink.send(slot, input.after(), slot);'],
];
const moduleOf = text => import('data:text/javascript,' + encodeURIComponent(text));

function observe(run, keyKind, failure) {
  const events = [];
  const effect = (kind, detail) => {
    events.push([kind, detail]);
    if (failure === kind) throw marker;
  };
  const symbol = Symbol.for(property);
  const key = keyKind === 'convert' ? {[Symbol.toPrimitive](hint) {
    effect('key', hint);
    return property;
  }} : keyKind === 'symbol' ? symbol : property;
  function shape(value) {
    if (value === target) return 'proxy';
    if (value === produced) return 'factory result';
    if (value && typeof value === 'object') {
      return Reflect.ownKeys(value).map(name => [String(name), value[name]]);
    }
    return value;
  }
  const late = () => { effect('late callee'); return 'late'; };
  const sink = {get send() {
    effect('get callee');
    return function (...args) {
      effect('call', [this === sink, args.map(shape), args[0] === args[2]]);
      return args.map(shape);
    };
  }};
  const mutate = () => Object.defineProperty(sink, 'send', {value: late, configurable: true});
  const target = new Proxy({}, {set(_, name, value) {
    effect('set', [String(name), value]);
    mutate();
    return true;
  }});
  const produced = Object.create(null);
  const factory = function (value, argument) {
    effect('factory', [this === input, argument === input, shape(value)]);
    return produced;
  };
  const input = {
    get factory() {
      effect('get factory');
      return factory;
    },
    get value() { effect('value'); return 17; },
    get target() { effect('get target'); return target; },
    make() { effect('make'); return target; },
    take() { effect('take'); return 'take result'; },
    after() { effect('after'); return 'after result'; },
  };
  Object.defineProperty(Object.prototype, property, {
    configurable: true,
    set(value) { effect('inherited set', value); mutate(); },
  });
  try {
    try { return {events, result: run(sink, key, input, factory)}; }
    catch (error) {
      assert.equal(error, marker);
      return {events, error: failure};
    }
  } finally {
    delete Object.prototype[property];
  }
}

let comparisons = 0;
try {
  for (const [name, body] of cases) {
    const text = `export function run(sink, key, input, factory) { let slot; ${body} }`;
    const original = await moduleOf(text);
    for (const opt of [0, 2]) {
      const stem = `${name}-O${opt}`;
      const source = join(root, stem + '.js');
      const abc = join(root, stem + '.abc');
      const output = join(root, stem);
      writeFileSync(source, text);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js',
        '--target-api-version=18', `--opt-level=${opt}`, `--output=${abc}`, source]);
      execFileSync(engine, [abc, output, '--debug-artifacts', '--workers', '8']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(row => ['.mjs', '.ets'].some(ext => row.planned_source?.endsWith(`/${stem}${ext}`)));
      assert.ok(record?.source_complete, stem + ' ' + JSON.stringify(record?.source_failure));
      const recovered = await moduleOf(readFileSync(join(output, record.source), 'utf8'));
      for (const key of ['string', 'convert', 'symbol']) {
        for (const failure of [null, 'get callee', 'get factory', 'get target', 'key',
          'value', 'inherited set', 'set', 'make', 'take', 'after', 'factory', 'call']) {
          assert.deepEqual(observe(recovered.run, key, failure), observe(original.run, key, failure),
            `${stem} key=${key} failure=${failure}`);
          ++comparisons;
        }
      }
    }
  }
  console.log(JSON.stringify({comparisons}));
} finally {
  rmSync(root, {recursive: true, force: true});
}
