import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [structure, semantic, compiler] = process.argv.slice(2);
const root = mkdtempSync(join(tmpdir(), 'abcd-native-snapshot-'));
const cases = [
  {name: 'empty', body: 'for (const item of iterable) {}'},
  {name: 'continue', body: 'for (const item of iterable) { if (item === 1) continue; }'},
  {name: 'conditional', body: 'if (visit(null)) { for (const item of iterable) {} }'},
  {name: 'two-loops', body: 'for (const item of iterable) {} result = finish(); for (const item of iterable) {}'},
  {name: 'nested-catch', body: 'for (const item of iterable) { try { visit(item); } catch (error) { last = error; } }'},
  {name: 'selected-snapshot', initialize: 'let result = enterLoop ? finish() : visit(0);',
    body: 'visit(null); for (const item of iterable) {}', tail: 'return visit(3);'},
  {name: 'split-snapshot', initialize: 'let result; if (enterLoop) result = finish(); else result = visit(0);',
    body: 'visit(null); for (const item of iterable) {} result = visit(1); for (const item of iterable) {}',
    tail: 'return visit(3);'},
  {name: 'changed-backedge', body: 'for (const item of iterable) { result = item; visit(item); }', varying: true},
  {name: 'changed-constant', body: 'for (const item of iterable) { result = false; visit(item); }', varying: true},
  {name: 'changed-after-call', body: 'for (const item of iterable) { visit(item); result = finish(); }', varying: true},
  {name: 'changed-on-continue',
    body: 'for (const item of iterable) { if (visit(item)) { result = finish(); continue; } }', varying: true},
];

function trace(run, failure, enterLoop, length) {
  const events = [];
  const error = {};
  const event = name => {
    events.push(name);
    if (failure === name) throw error;
  };
  let acquisition = 0;
  const iterable = {[Symbol.iterator]() {
    const loop = ++acquisition;
    event(`acquire:${loop}`);
    let index = 0;
    const iterator = {
      get next() {
        event(`next-get:${loop}`);
        return function () {
          assert.equal(this, iterator);
          const at = index++;
          event(`next:${loop}:${at}`);
          return {get done() { event(`done:${loop}:${at}`); return at >= length; },
            get value() { event(`value:${loop}:${at}`); return at + 1; }};
        };
      },
      return() { event(`close:${loop}`); return {}; },
    };
    return iterator;
  }};
  let finishes = 0;
  try {
    const result = run(iterable,
      value => { event(`visit:${value}`); return enterLoop; },
      () => { event(`finish:${++finishes}`); return `saved:${finishes}`; }, enterLoop);
    return {events, result: result === error ? 'caught value' : result};
  } catch (thrown) {
    if (thrown !== error) throw thrown;
    return {events, threw: true};
  }
}

let comparisons = 0;
try {
  for (const {name, body, initialize = 'let result = null;', tail = 'result = finish(); visit(result);', varying = false} of cases) {
    const code = `export function run(iterable, visit, finish, enterLoop) {
      ${initialize}
      let last = null;
      try { ${body} ${tail} }
      catch (error) { return result; }
      return last;
    }`;
    const expected = (await import('data:text/javascript,' + encodeURIComponent(code))).run;
    const src = join(root, name + '.js');
    writeFileSync(src, code);
    for (const level of [0, 2]) {
      const label = `${name}-O${level}`;
      const output = join(root, label);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js',
        '--target-api-version=18', `--opt-level=${level}`, `--output=${abc}`, src]);
      execFileSync(structure, [abc, output, '--value-source']);
      const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = manifest.records.find(entry => entry.source_status !== 2);
      if (varying && !record.source_complete) {
        // Lookup and acquisition share a save. The first unresolved snapshot
        // must be at the first repeated step or later, with a real throw edge.
        const {method, tree} = record.source_failure;
        assert.ok(tree?.location.edge !== undefined, `${label} ${JSON.stringify(record.source_failure)}`);
        const instructions = execFileSync(semantic, [abc, String(method), '--instructions'], {encoding: 'utf8'})
          .trim().split('\n').map(line => JSON.parse(line));
        const callThis0 = 0x2d; // Dynamic CALLTHIS0_IMM8_V8 in the locked ISA.
        const step = instructions.find(row => row.opcode === callThis0);
        assert.ok(step && tree.location.pc >= step.pc, `${label} ${JSON.stringify(tree.location)}`);
        continue;
      }
      assert.ok(record.source_complete, `${label} ${JSON.stringify(record.source_failure)}`);
      const {run} = await import(pathToFileURL(join(output, record.source)));
      for (const length of [0, 2])
        for (const enterLoop of [false, true])
          for (const failure of [undefined, 'acquire:1', 'next-get:1', 'next:1:0', 'next:1:1',
            'done:1:0', 'value:1:1', 'next-get:2', 'next:2:1', 'done:2:0', 'visit:0', 'visit:1', 'visit:3', 'finish:1',
            'finish:2', 'visit:saved:1', 'visit:saved:2']) {
            assert.deepEqual(trace(run, failure, enterLoop, length), trace(expected, failure, enterLoop, length), label);
            ++comparisons;
          }
    }
  }
  console.log(`${comparisons} O0/O2 native iterator snapshot comparisons`);
} finally {
  rmSync(root, {recursive: true, force: true});
}
