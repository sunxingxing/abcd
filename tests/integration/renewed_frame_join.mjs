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
const recover = (label, level, program) => {
  const input = join(directory, label + '.js');
  const abc = join(directory, label + '.abc');
  const output = join(directory, label);
  writeFileSync(input, program);
  execFileSync(compiler, ['--module', '--merge-abc', '--extension=js',
    `--opt-level=${level}`, `--output=${abc}`, input]);
  execFileSync(structure, [abc, output, '--debug-artifacts', '--workers', '8']);
  const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
  const record = records.find(row => row.source_status !== 2);
  return {record, output};
};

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
    const {record, output} = recover(label, level, program);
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
  const repeated = `let root = {label: "root"};
    class Fixture {
      static run(consume, decide) {
        for (let i = 0; i < 3; ++i) {
          const read = () => i;
          try { decide(read); }
          catch (error) { consume(read, error, root); }
        }
      }
    }
    export {Fixture};`;
  const trace = ({Fixture}) => {
    const saved = [];
    const handled = [];
    Fixture.run((read, error, root) => handled.push({read, message: error.message, root: root.label}), read => {
      saved.push(read);
      if (read() !== 1) throw Error('visit ' + read());
    });
    return {values: saved.map(read => read()),
      handled: handled.map(({read, message, root}) => [read(), message, root])};
  };
  const expected = {values: [0, 1, 2], handled: [[0, 'visit 0', 'root'], [2, 'visit 2', 'root']]};
  assert.deepEqual(trace(await load(repeated)), expected);
  for (const level of [0, 2]) {
    const label = `repeat-O${level}`;
    const {record, output} = recover(label, level, repeated);
    assert.equal(record.source_status, 0, label);
    const source = readFileSync(join(output, record.source), 'utf8');
    assert.deepEqual(trace(await load(source)), expected, label);
  }

  const numericProgram = (capture, update) => `let root = {label: "root"};
    class Fixture {
      static intact(value) { return value + 1; }
      static async run(limit, consume, decide) {
        let n = 3;
        try {
          try {
            for (let i = 0; i < n; ++i) {
              ${capture === 'register' ? 'const current = i;' : ''}
              const read = () => ${capture === 'register' ? 'current' : 'i'};
              consume(read);
              if (await decide(read)) return ["returned", i];
            }
          } finally { ${update} }
        } catch (error) { return ["caught", consume(error, root)]; }
        return ["done", n];
      }
    }
    export {Fixture};`;
  const observeNumeric = async ({Fixture}, mode, limit = 0) => {
    const reads = [];
    const errors = [];
    const result = await Fixture.run(limit, (value, root) => {
      if (root) {
        errors.push([value.name, root.label]);
        return value.message;
      }
      reads.push(value);
    }, read => {
      if (mode === 'throw' && read() === 1) throw new RangeError('decision');
      if (mode === 'reject' && read() === 1) return Promise.reject(new RangeError('decision'));
      return mode === 'return' && read() === 1;
    });
    return {result, errors, captures: reads.map(read => read())};
  };
  for (const level of [0, 2]) {
    for (const capture of ['register', 'lexical']) {
      const label = `number-${capture}-O${level}`;
      const program = numericProgram(capture, '++n;');
      const {record, output} = recover(label, level, program);
      assert.equal(record.source_status, 0, label);
      const original = await load(program);
      const emitted = await load(readFileSync(join(output, record.source), 'utf8'));
      for (const mode of ['exhaust', 'return', 'throw', 'reject']) {
        const expected = await observeNumeric(original, mode);
        if (mode === 'throw' || mode === 'reject') {
          assert.deepEqual(expected, {result: ['caught', 'decision'], errors: [['RangeError', 'root']],
            captures: [0, 1]}, `${label}/${mode}`);
        }
        assert.deepEqual(await observeNumeric(emitted, mode), expected, `${label}/${mode}`);
      }
    }
    const label = `conversion-O${level}`;
    const program = numericProgram('register', '++limit; limit + 1;');
    const {record} = recover(label, level, program);
    assert.equal(record.source_status, 4, label);
    assert.deepEqual(record.source_omitted_members[0].causes, cause, label);
    const original = await load(program);
    const valueOf = {valueOf() { throw new RangeError('conversion'); }};
    const converted = await observeNumeric(original, 'exhaust', valueOf);
    assert.deepEqual(converted, {result: ['caught', 'conversion'], errors: [['RangeError', 'root']],
      captures: [0, 1, 2]}, label);
    const mixed = await observeNumeric(original, 'exhaust', 1n);
    assert.equal(mixed.result[0], 'caught', label);
    assert.deepEqual(mixed.errors, [['TypeError', 'root']], label);
    assert.deepEqual(mixed.captures, [0, 1, 2], label);
  }
} finally {
  rmSync(directory, {recursive: true, force: true});
}
