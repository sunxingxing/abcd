import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [structure, semantic, compiler] = process.argv.slice(2);
const root = mkdtempSync(join(tmpdir(), 'abcd-close-exception-edges-'));
const returnLoop = 'for (const v of iterable) { if (check(v)) { result = change(v); return result; } }';
const bodies = {
  'return': returnLoop,
  'nested': `try { ${returnLoop} } catch (e) { log(e); throw e; }`,
  'two-exits': 'for (const v of iterable) { if (check(v)) { result = change(v); return result; } if (check(v)) return result; }',
  'conditional': 'for (const v of iterable) { const yes = check(v); if (yes && check(v)) { result = change(v); return result; } }',
  'break': 'for (const v of iterable) { if (check(v)) { result = change(v); break; } } log(result);',
};
// Pinned dynamic ISA noteq. The compiler compares its private close sentinel
// before dispatching the real failure to the same handler.
const notEqual = 0x10;

try {
  for (const [name, body] of Object.entries(bodies)) {
    const input = join(root, name + '.js');
    const code = `export function run(iterable, check, change, log) {
      let result = null; try { ${body} } catch (e) { return result; } return result;
    }`;
    writeFileSync(input, code);
    for (const api of [12, 18]) for (const level of [0, 2]) {
      const label = `${name}-${api}-O${level}`;
      const output = join(root, label);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js',
        `--target-api-version=${api}`, `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(structure, [abc, output, '--value-source']);
      const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = manifest.records.find(entry => entry.source_status !== 2);
      if (record.source_complete) {
        const {run} = await import(pathToFileURL(join(output, record.source)));
        const error = {};
        for (const failure of [undefined, 'getter', 'call']) {
          const log = [];
          const iterable = {[Symbol.iterator]() {
            return {next() { return {done: false, value: 7}; }, get return() {
              if (failure === 'getter') throw error;
              return () => { if (failure === 'call') throw error; return {}; };
            }};
          }};
          assert.equal(run(iterable, () => true, x => x + 1, value => log.push(value)), 8, label);
          if (name === 'nested' && failure) assert.deepEqual(log, [error], label);
        }
        continue;
      }
      const {method, tree} = record.source_failure;
      assert.ok(tree?.census && Number.isInteger(tree.location.edge), `${label} ${JSON.stringify(record.source_failure)}`);
      const instructions = execFileSync(semantic, [abc, String(method), '--instructions'], {encoding: 'utf8'})
        .trim().split('\n').map(line => JSON.parse(line));
      const failure = instructions.find(item => item.pc === tree.location.pc);
      assert.ok(failure?.exception_edge?.explicit_throw, `${label} ${JSON.stringify(failure)}`);
      const handler = failure.exception_edge.handler_pc;
      assert.ok(instructions.some(item => item.pc < failure.pc && item.opcode === notEqual &&
        item.exception_edge?.handler_pc === handler), label);
    }
  }
} finally {
  rmSync(root, {recursive: true, force: true});
}
