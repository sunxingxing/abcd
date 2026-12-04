import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';

const [structure, compiler] = process.argv.slice(2);
const directory = mkdtempSync(join(tmpdir(), 'abcd-renewed-frame-join-'));
const cause = [
  {domain: 'abcd::source::PhasedMethodError', value: 2},
  {domain: 'abcd::analysis::EnvironmentFlowError', value: 4},
  {domain: 'abcd::analysis::EnvironmentRenewalError', value: 9},
];
const load = source => import('data:text/javascript,' + encodeURIComponent(source));
const emitFinally = statement => `try { ${statement} } finally { ++limit; }`;

try {
  for (const level of [0, 2]) for (const outerFinally of [true, false]) {
    const statements = `const read = () => i;
      consume(read);
      if (await decide(read)) return;`;
    const loop = body => `for (let i = 0; i < limit; ++i) { ${body} }`;
    const program = `let outer = { label: "root" };
      class Fixture {
        static intact(value) { return value + 1; }
        static async run(limit, consume, decide) {
          try { ${outerFinally ? emitFinally(loop(statements)) : loop(emitFinally(statements))} }
          catch (error) { return consume(error, outer); }
          return outer;
        }
      }
      export { Fixture };`;
    const label = `${outerFinally ? 'outside' : 'inside'}-O${level}`;
    const input = join(directory, label + '.js');
    const abc = join(directory, label + '.abc');
    const output = join(directory, label);
    writeFileSync(input, program);
    execFileSync(compiler, ['--module', '--merge-abc', '--extension=js',
      `--opt-level=${level}`, `--output=${abc}`, input]);
    execFileSync(structure, [abc, output, '--debug-artifacts', '--workers', '8']);
    const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
    const record = records.find(row => row.source_status !== 2);
    assert.equal(record.source_status, outerFinally ? 4 : 0, label);
    const source = readFileSync(join(output, record.source ?? record.incomplete_source), 'utf8');
    const {Fixture} = await load(source);
    assert.equal(Fixture.intact(5), 6, label);
    if (outerFinally) {
      const [omitted] = record.source_omitted_members;
      assert.equal(record.source_omitted_members.length, 1, label);
      assert.deepEqual(omitted.causes, cause, label);
      assert.deepEqual(omitted.later_failure.causes, [cause[1]], label);
      assert.equal(omitted.later_failure.location.method, omitted.method, label);
      assert.ok(omitted.later_failure.location.pc > omitted.pc, label);
      assert.ok(omitted.later_failure.location.working_pc > omitted.working_pc, label);
      assert.equal(Fixture.run, undefined, label);
      continue;
    }
    const original = (await load(program)).Fixture;
    for (const arrival of ['exhausted', 'returned', 'rejected', 'thrown']) {
      const observe = async target => {
        const marker = {};
        const reads = [];
        const result = await target.run(arrival === 'exhausted' ? 0 : 2, (value, outer) => {
          if (value === marker) return outer.label;
          reads.push(value);
        }, () => {
          if (arrival === 'thrown') throw marker;
          if (arrival === 'rejected') return Promise.reject(marker);
          return true;
        });
        return {result, reads: reads.map(read => read())};
      };
      assert.deepEqual(await observe(Fixture), await observe(original), `${label}/${arrival}`);
    }
  }
} finally {
  rmSync(directory, {recursive: true, force: true});
}
