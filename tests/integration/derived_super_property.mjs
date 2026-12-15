// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [structure, compiler] = process.argv.slice(2);
const base = `
export class Base {
  constructor(mode) {
    if (mode === 1) throw new RangeError();
    if (mode === 2) return {token: 9};
    this.token = 4;
  }
}
`;
const initialize = 'super(mode); this.first = [280];';
const cases = [
  {name: 'named_read', body: `${initialize} this.second = super.read;`},
  {name: 'named_call', body: `${initialize} this.second = super.read(7);`},
  {name: 'computed_read', body: `${initialize} this.second = super[1];`},
  {name: 'captured_read', body: `${initialize} this.getCaptured = () => this.token; this.second = super[1];`},
  {name: 'captured_branch', body: `${initialize} this.getCaptured = () => this.token;
    if (mode) this.second = super[1]; else this.second = super.read;`},
  {name: 'phased_capture', body: `${initialize} this.getCaptured = () => this.token;
    try { this.second = super[1]; } catch (error) { this.observedError = error; throw error; }`},
  {name: 'named_write', body: `${initialize} super.read = 7;`},
  {name: 'computed_write', body: `${initialize} super[1] = 7;`},
  {name: 'aggregate_write', body: 'super(mode); super.read = [{nested: [mode]}];'},
  {name: 'handler', body: `try { ${initialize} this.second = super.read(7); } catch (error) { throw error; }`},
  {name: 'spread', args: '...args', body: 'super(...args); this.first = [280]; this.second = super.read(7);'},
  {name: 'spread_arrow', args: '...args', body: 'super(...args); this.getCaptured = () => super.read(7);'},
  {name: 'spread_arrow_collision', className: 'arg0', args: '...args',
    body: 'super(...args); this.getCaptured = () => super.read(7);'},
  {name: 'spread_arrow_handler', args: '...args',
    body: 'try { super(...args); this.getCaptured = () => super.read(7); } catch (error) { throw error; }'},
  {name: 'uninitialized', body: 'this.second = super.read(7); super(mode);', refused: true},
  {name: 'unknown_key', args: 'mode, key', body: `${initialize} this.second = super[key];`, ark: 'ldsuperbyvalue'},
  {name: 'computed_call', args: 'mode, getKey', body: `${initialize} this.second = super[getKey()](7);`, ark: 'ldsuperbyvalue'},
  {name: 'computed_handler', args: 'mode, getKey', body: `${initialize}
    try { this.second = super[getKey()]; } catch (error) { this.observedError = error; throw error; }`, ark: 'ldsuperbyvalue'},
  {name: 'unknown_write_key', args: 'mode, getKey', body: `${initialize} super[getKey()] = 7;`, ark: 'stsuperbyvalue'},
  {name: 'effectful_store', args: 'mode, rhs', body: `${initialize} super.read = rhs();`},
  {name: 'array_spread_store', args: 'mode, input', body: 'super(mode); super.read = [...input];'},
  {name: 'object_spread_store', args: 'mode, input', body: 'super(mode); super.read = {...input};'},
  {name: 'object_key_store', args: 'mode, key', body: 'super(mode); super.read = {[key]: 1};'},
  {name: 'object_prototype_store', args: 'mode, proto', body: 'super(mode); super.read = {__proto__: proto};'},
];

function storedOperand(name, observe, scenario) {
  switch (name) {
    case 'effectful_store': return () => observe('rhs', 17);
    case 'array_spread_store': {
      const input = [0];
      Object.defineProperty(input, '0', {get() { return observe('array element', 17); }});
      return input;
    }
    case 'object_spread_store': return {get value() { return observe('spread getter', 17); }};
    case 'object_key_store': return {toString() { return observe('key conversion', 'converted'); }};
    case 'object_prototype_store': return scenario === 'plain' ? null : Object.prototype;
    default: return undefined;
  }
}

async function evaluate(file, name) {
  const {Base, default: Child} = await import(pathToFileURL(file).href);
  Object.defineProperty(Child.prototype, 'read', {
    get() { throw new EvalError(); },
    set() { throw new EvalError(); },
  });
  const outcomes = [];
  for (const mode of [0, 1, 2]) {
    for (const scenario of ['plain', 'getter', 'setter', 'method', 'uncallable']) {
      const notes = [];
      const failure = new SyntaxError();
      const operand = storedOperand(name, (event, value) => {
        notes.push(event);
        if (scenario === 'getter') throw failure;
        return value;
      }, scenario);
      for (const key of ['read', '1']) {
        Object.defineProperty(Base.prototype, key, {
          configurable: true,
          get() {
            notes.push(['get', key, this.token, this.first?.[0], typeof this.getCaptured === 'function']);
            if (scenario === 'getter') throw failure;
            if (scenario === 'uncallable') return 0;
            return function (value) {
              notes.push(['call', this.token, value]);
              if (scenario === 'method') throw failure;
              return this.token + value;
            };
          },
          set(value) {
            notes.push(['set', key, this.token, this.first?.[0], value]);
            if (scenario === 'setter') throw failure;
            this.written = value;
          },
        });
      }
      try {
        const result = new Child(mode, operand);
        const {token, first, written, second} = result;
        const prototype = name === 'object_prototype_store' && Object.getPrototypeOf(written) === operand;
        outcomes.push({token, first, written, prototype, captured: result.getCaptured?.(),
          second: typeof second === 'function' ? 'function' : second, notes});
      } catch (error) {
        outcomes.push({error: error.name, same: error === failure, notes});
      }
    }
  }
  return outcomes;
}

async function receiverPrefixCases(directory) {
  const variants = [
    {name: 'receiver_named', body: 'super(argument()); this.touch(value());'},
    {name: 'receiver_computed', body: 'super(argument()); this[key()](value());'},
    {name: 'receiver_write', body: 'super(argument()); this.written = value();'},
    {name: 'receiver_delayed', body: 'invoke(effect(), super(argument()));', delayed: true},
  ];
  async function observe(file) {
    const {make} = await import(pathToFileURL(file).href);
    const results = [];
    for (const alternate of [false, true]) {
      for (const failure of [undefined, 'argument', 'super', 'key', 'getter', 'value', 'method', 'setter', 'effect']) {
        const trace = [];
        const thrown = new TypeError();
        let receiver;
        function mark(stage, result) {
          trace.push(stage);
          if (failure === stage) throw thrown;
          return result;
        }
        class Parent {
          constructor(input) {
            mark('super');
            receiver = alternate ? {} : this;
            receiver.input = input;
            Object.defineProperties(receiver, {
              touch: {get() {
                assert.equal(this, receiver);
                return mark('getter', function (argument) {
                  assert.equal(this, receiver);
                  this.result = mark('method', argument);
                });
              }},
              written: {set(value) {
                assert.equal(this, receiver);
                this.result = mark('setter', value);
              }},
            });
            return receiver;
          }
        }
        try {
          const value = make(Parent, () => mark('argument', 13), () => mark('key', 'touch'),
            () => mark('value', 17), () => mark('effect', 23), (first, object) => {
              assert.equal(object, receiver);
              object.result = mark('invoke', first);
              return object;
            });
          assert.equal(value, receiver);
          results.push([value.input, value.result, trace]);
        } catch (error) {
          assert.equal(error, thrown);
          results.push([null, null, trace]);
        }
      }
    }
    return results;
  }
  for (const {name, body, delayed = false} of variants) {
    const original = join(directory, name + '.mjs');
    writeFileSync(original, `
      export function make(Parent, argument, key, value, effect, invoke) {
        class Item extends Parent { constructor() { ${body} } }
        return new Item();
      }
    `);
    const expected = await observe(original);
    const extension = delayed ? 'js' : 'ts';
    for (const level of [0, 2]) {
      const output = join(directory, `${name}-O${level}`);
      const compile = (source, path) => execFileSync(compiler, ['--module', '--merge-abc',
        `--extension=${extension}`, `--opt-level=${level}`, `--output=${path}`, source]);
      compile(original, output + '.abc');
      execFileSync(structure, [output + '.abc', output, '--debug-artifacts', '--workers', '8']);
      const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = manifest.records.find(record => record.source_status !== 2);
      assert.equal(record.source_complete, true, JSON.stringify(record));
      const recovered = join(output, record.source);
      if (!delayed) assert.match(readFileSync(recovered, 'utf8'), /super\([^;]+\);\s+this(?:\.|\[)/);
      compile(recovered, output + '-emitted.abc');
      assert.deepEqual(await observe(recovered), expected, name);
    }
  }
}

const temp = mkdtempSync(join(tmpdir(), 'abcd-derived-super-'));
try {
  for (const {name, args = 'mode', className = 'Child', body, refused = false, ark} of cases) {
    const text = `${base}\nexport default class ${className} extends Base { constructor(${args}) { ${body} } }\n`;
    const input = join(temp, name + '.js');
    const original = join(temp, name + '.mjs');
    writeFileSync(input, text);
    writeFileSync(original, text);
    const expected = refused || ark ? undefined : await evaluate(original, name);
    for (const level of [0, 2]) {
      const output = join(temp, `${name}-O${level}`);
      const abc = output + '.abc';
      execFileSync(compiler, [
        '--module', '--merge-abc', `--opt-level=${level}`, '--extension=js',
        `--record-name=${name}`, `--output=${abc}`, input,
      ]);
      execFileSync(structure, [abc, output, '--debug-artifacts', '--workers', '8']);
      const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const records = manifest.records.filter(record => record.source_status !== 2);
      assert.equal(records.length, 1, name);
      const [record] = records;
      const label = `${name} O${level}`;
      assert.equal(record.source_complete, !refused, `${label} ${JSON.stringify(record.source_failure)}`);
      if (refused) {
        assert.equal(record.executable, false, label);
        continue;
      }
      const source = join(output, record.source);
      if (ark) {
        assert.match(record.source, /\.ets$/, label);
        const assembly = execFileSync(compiler, [
          '--module', '--merge-abc', `--opt-level=${level}`, '--extension=ts', '--dump-assembly',
          `--record-name=${name}`, `--output=${output}-roundtrip.abc`, source,
        ], {encoding: 'utf8'});
        assert.match(assembly, new RegExp(`\\b${ark}\\b`), label);
        continue;
      }
      assert.match(record.source, /\.mjs$/, label);
      assert.deepEqual(await evaluate(source, name), expected, label);
      if (name === 'named_call' || name === 'spread_arrow') {
        const mutation = output + '-wrong-base.mjs';
        const printed = readFileSync(source, 'utf8');
        assert.match(printed, /super\.read/);
        writeFileSync(mutation, printed.replaceAll('super.read', 'this.read'));
        assert.notDeepEqual(await evaluate(mutation, name), expected, 'must detect an incorrect lookup base');
      }
    }
  }
  await receiverPrefixCases(temp);
} finally {
  rmSync(temp, {recursive: true, force: true});
}
