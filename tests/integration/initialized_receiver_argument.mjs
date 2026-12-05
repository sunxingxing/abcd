import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const [engine, compiler] = process.argv.slice(2);
const work = mkdtempSync(join(process.cwd(), 'abcd-initialized-receiver-'));
const fixtures = [
  ['assignment', 'super(); this.callback = () => { this.title = api.emit(this?.first?.second); };'],
  ['return', 'super(); this.callback = () => api.emit(this?.first?.second?.third);'],
  ['before_super', 'super(() => api.emit(this?.first?.second));'],
  ['super_call', 'super(); super.observe(api);', true],
  ['super_computed_call', 'super(); super[17](api);', true],
  ['super_store', 'super(); super.observe = api;', true],
  ['super_computed_store', 'super(); super[17] = api;', true],
];
const load = async source => (await import(`data:text/javascript,${encodeURIComponent(source)}`)).extend;

function observe(extend, depth, fail) {
  const events = [];
  const token = {};
  const event = (label, value) => {
    events.push(label);
    if (label === fail) throw token;
    return value;
  };
  class Base {
    get first() {
      // A later argument getter can replace the callee already acquired.
      Object.defineProperty(api, 'emit', {value() { return event('replacement', -1); }});
      return event('first', depth < 1 ? null : {
        get second() {
          return event('second', depth < 2 ? undefined : {
            label: 23,
            get third() { return event('third', 29); },
          });
        },
      });
    }
    set title(value) { event('set title', value); this.saved = value; }
  }
  const api = {get emit() {
    return event('get emit', function(value) {
      assert.equal(this, api);
      return event('invoke', typeof value === 'object' ? value.label : value);
    });
  }};
  const instance = new (extend(Base))(api);
  let result;
  try { result = instance.callback.call({first: 'foreign receiver'}); }
  catch (error) { assert.equal(error, token); result = 'threw'; }
  return {events, result, saved: instance.saved};
}

function observeSuper(extend, replacement, fail) {
  const events = [];
  const fault = {};
  const argument = {};
  let receiver;
  const event = label => {
    events.push(label);
    if (label === fail) throw fault;
  };
  class Base {
    constructor() { receiver = this; event('construct'); }
  }
  const View = extend(Base);
  const home = replacement ? Object.create(Base.prototype) : Base.prototype;
  const owner = replacement ? 'replacement' : 'base';
  for (const key of ['observe', '17']) {
    Object.defineProperty(home, key, {
      get() {
        assert.equal(this, receiver);
        event(`get ${owner}/${key}`);
        return function(value) {
          assert.equal(this, receiver);
          assert.equal(value, argument);
          event('call');
        };
      },
      set(value) {
        assert.equal(this, receiver);
        assert.equal(value, argument);
        event(`set ${owner}/${key}`);
      },
    });
  }
  if (replacement) Object.setPrototypeOf(View.prototype, home);
  try {
    const value = new View(argument);
    assert.equal(value, receiver);
    return {events, threw: false};
  } catch (error) {
    assert.equal(error, fault);
    return {events, threw: true};
  }
}

let comparisons = 0;
let superComparisons = 0;
try {
  for (const [name, body, implicitSuper] of fixtures) {
    const source = `export function extend(Base) {
      return class Box extends Base { constructor(api) { ${body} } };
    }`;
    const input = join(work, name + '.js');
    writeFileSync(input, source);
    const original = await load(source);
    for (const opt of [0, 2]) {
      const output = join(work, `${name}-O${opt}`);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=17',
        `--record-name=${name}`, `--opt-level=${opt}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--value-source', '--language-source', '--debug-artifacts', '--workers', '8']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.planned_source?.endsWith(`/${name}.mjs`));
      assert.ok(record, output);
      if (name === 'before_super') {
        class Base { constructor(callback) { callback(); } }
        let lookedUp = false;
        const api = {get emit() { lookedUp = true; return () => assert.fail('argument must throw first'); }};
        assert.throws(() => new (original(Base))(api), ReferenceError);
        assert.equal(lookedUp, true);
        assert.equal(record.source_complete, false, 'the throwing receiver needs its own order proof');
        assert.ok(record.source_failure?.causes.some(
          cause => cause.domain === 'abcd::source::CallReferenceError'), output);
        continue;
      }
      assert.equal(record.source_complete, true, `${output}: ${JSON.stringify(record.source_failure)}`);
      const recovered = await load(readFileSync(join(output, record.source), 'utf8'));
      if (implicitSuper) {
        for (const replacement of [false, true]) {
          const {events} = observeSuper(original, replacement);
          for (const fail of [undefined, ...events]) {
            assert.deepEqual(observeSuper(recovered, replacement, fail),
              observeSuper(original, replacement, fail), `${name}/O${opt}/${replacement}/${fail}`);
            ++superComparisons;
          }
        }
        continue;
      }
      for (const depth of [0, 1, 2]) {
        const {events} = observe(original, depth);
        assert.deepEqual(events.slice(0, 2), ['get emit', 'first']);
        for (const fail of [undefined, ...events]) {
          assert.deepEqual(observe(recovered, depth, fail), observe(original, depth, fail),
            `${name}/O${opt}/${depth}/${fail}`);
          ++comparisons;
        }
      }
    }
  }
  console.log(`Initialized receiver arguments: ${comparisons} behavioral comparisons`);
  console.log(`Implicit super receivers: ${superComparisons} behavioral comparisons`);
} finally {
  rmSync(work, {recursive: true, force: true});
}
