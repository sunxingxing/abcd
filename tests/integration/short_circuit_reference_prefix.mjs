import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [structure, compiler, semantic] = process.argv.slice(2);
const root = mkdtempSync(join(tmpdir(), 'abcd-reference-prefix-'));
const tests = ['a', 'b', 'c', 'd'].map(key => `(input.read()?.${key} ?? 0) <= 0`);
const cases = [
  {name: 'right', predicate: `input.leading || ${tests[0]}`},
  {name: 'left', predicate: `${tests[0]} || input.leading`},
  {name: 'or', predicate: tests.join(' || ')},
  {name: 'and', predicate: tests.join(' && ')},
  {name: 'computed', predicate: tests.slice(0, 2).join(' || '), callee: 'widget[input.key]'},
  {name: 'closure', predicate: tests.slice(0, 3).join(' || '), deferred: true},
  {name: 'right-call', predicate: 'input.leading && input.accept(input.read()?.a ?? 0)'},
  {name: 'right-call-two-inputs', predicate: 'input.leading && input.accept(input.read()?.a ?? 0, input.read()?.b ?? 0)'},
  {name: 'right-computed-call', predicate: 'input.leading && input[input.innerKey](input.read()?.a ?? 0, input.read()?.b ?? 0)'},
  {name: 'right-call-closure', predicate: 'input.leading && input.accept(input.read()?.a ?? 0, input.read()?.b ?? 0)', deferred: true},
  {name: 'right-call-three-levels', predicate: `input.leading && input.accept(
    input.ready && input.accept(input.read()?.a ?? 0, input.read()?.b ?? 0) ? input.yes : input.no,
    input.read()?.c ?? 0)`},
];

function observe(run, values, fault, deferred) {
  const events = [];
  const widget = {};
  const marker = new Error('original');
  const step = event => {
    events.push(event);
    if (fault === event) throw marker;
  };
  Object.defineProperty(widget, 'render', {configurable: true, get() {
    step('callee');
    if (fault === 'noncallable') return 5;
    return function (value, tail) {
      assert.equal(this, widget);
      step('call');
      return [value, tail];
    };
  }});
  let index = 0;
  const input = {
    read() {
      assert.equal(this, input);
      const value = values[index++];
      step(`read ${index}`);
      if (fault === 'replace') Object.defineProperty(widget, 'render', {value() { step('replacement'); }});
      if (fault === 'replace inner') Object.defineProperty(input, 'accept', {value() { step('inner replacement'); }});
      if (value === null || value === undefined) return value;
      const source = {};
      for (const key of ['a', 'b', 'c', 'd']) Object.defineProperty(source, key, {get() {
        step(`get ${key}`);
        if (value === 'undefined property') return undefined;
        return {[Symbol.toPrimitive]() { step(`coerce ${key}`); return value; }};
      }});
      return source;
    },
    get leading() { step('leading'); return values[4] ?? (values[0] === 0); },
    get ready() { step('ready'); return values[1] !== 1; },
    get accept() {
      step('inner callee');
      return function (left, right) {
        assert.equal(this, input);
        step('inner call');
        return left <= 0 && (right === undefined || right <= 0);
      };
    },
    get innerKey() { step('inner key'); return 'accept'; },
    get key() { step('key'); return 'render'; },
    get yes() { step('yes'); return 'selected'; },
    get no() { step('no'); return 'fallback'; },
    get tail() { step('tail'); return 17; },
  };
  try {
    const result = run(widget, input);
    return {events, result: deferred ? result() : result};
  } catch (error) {
    if (error === marker || error instanceof TypeError)
      return {events, error: error === marker ? 'original' : error.name};
    throw error;
  }
}

try {
  for (const {name, predicate, callee = 'widget.render', deferred} of cases) {
    const input = join(root, `${name}.js`);
    const expression = `${callee}(${predicate} ? input.yes : input.no, input.tail)`;
    const code = `export function run(widget, input) { return ${deferred ? `() => ${expression}` : expression}; }`;
    writeFileSync(input, code);
    const {run: original} = await import('data:text/javascript,' + encodeURIComponent(code));
    for (const api of [12, 18]) for (const level of [0, 2]) {
      const label = `${name}-${api}-O${level}`;
      const output = join(root, label);
      const abc = `${output}.abc`;
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js',
        `--target-api-version=${api}`, `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(structure, [abc, output, '--value-source']);
      const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = manifest.records.find(entry => entry.source_status !== 2);
      assert.ok(record?.source_complete, `${label} ${JSON.stringify(record?.source_failure)}`);
      const {run} = await import(pathToFileURL(join(output, record.source)));
      if (deferred) {
        const metadata = JSON.parse(readFileSync(join(output, record.metadata), 'utf8'));
        const target = metadata.methods.find(method => method.initial_kind === 'arrow').entity;
        const contextual = JSON.parse(execFileSync(semantic, [abc, String(target), '--function-source']));
        const {positions} = JSON.parse(readFileSync(join(output, record.method_positions), 'utf8'));
        assert.equal(contextual.source_complete, true);
        assert.equal(contextual.source_form, 'record');
        assert.equal(contextual.record, record.entity);
        assert.equal(contextual.requested_method, target);
        assert.equal(contextual.source, readFileSync(join(output, record.source), 'utf8'));
        assert.ok(contextual.method_positions.length > 0);
        assert.deepEqual(contextual.method_positions, positions.filter(span => span.method === target));
      }
      for (const values of [[1, 1, 1, 1], [0, 0, 0, 0], [null, undefined, 1, 0],
        [1, 1, 1, 0], [1, 0, 1, 0], [0, 1, 1, 1], ['undefined property', 1, 1, 1],
        [null, undefined, 1, 0, true], ['undefined property', 0, 1, 0, true]])
        for (const fault of [undefined, 'callee', 'noncallable', 'leading', 'key', 'read 1', 'read 2',
          'get a', 'get b', 'coerce a', 'coerce b', 'coerce d', 'replace', 'replace inner', 'yes', 'no',
          'tail', 'call', 'ready', 'inner key', 'inner callee', 'inner call'])
          assert.deepEqual(observe(run, values, fault, deferred), observe(original, values, fault, deferred),
            `${label} ${values} ${fault}`);
    }
  }
} finally {
  rmSync(root, {recursive: true, force: true});
}
