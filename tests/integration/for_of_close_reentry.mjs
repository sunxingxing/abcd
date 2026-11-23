import assert from 'node:assert/strict';
import {execFileSync, spawnSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';
import {checkReentry} from './for_of_close_reentry_oracle.mjs';

const [structure, compiler, disassembler, completionProbe] = process.argv.slice(2);
const directory = mkdtempSync(join(tmpdir(), 'abcd-close-reentry-'));
const cases = [
  {name: 'inner-return', ark: true, body: 'try { if (choose(x)) return saved; } catch (error) { report(x, error); }'},
  {name: 'inner-break', ark: true, body: 'try { if (choose(x)) break; } catch (error) { report(x, error); }'},
  {name: 'inner-continue', ark: true, body: 'try { if (choose(x)) return saved; } catch (error) { report(x, error); continue; }'},
  {name: 'nested-handlers', ark: true, body: 'try { try { if (choose(x)) return saved; } catch (e) { report(x, e); } } catch (e) { report(x, e); }'},
  {name: 'plain-return', body: 'if (choose(x)) return saved;'},
  {name: 'outer-handler', outer: true, body: 'if (choose(x)) return saved;'},
];

function methodOf(output, record) {
  const metadata = JSON.parse(readFileSync(join(output, record.metadata), 'utf8'));
  const [method] = metadata.methods.filter(entry => entry.runtime_name === 'run');
  assert.ok(method);
  return method.entity;
}

function checkArkSource(file, output, run, name) {
  for (const level of [0, 2]) {
    const abc = `${output}-roundtrip-O${level}.abc`;
    execFileSync(compiler, ['--module', '--merge-abc', '--extension=ts',
      '--target-api-version=18', `--opt-level=${level}`, `--output=${abc}`, file]);
    if (disassembler && run) {
      const assembly = abc + '.pa';
      execFileSync(disassembler, ['--verbose', abc, assembly]);
      checkReentry(readFileSync(assembly, 'utf8'), run, name, level);
    }
  }
}

try {
  for (const {name, body, ark = false, outer = false} of cases) {
    const loop = `for (const x of iterable) { ${body} }`;
    const implementation = outer ? `try { ${loop} } catch (error) { report(undefined, error); }` : loop;
    const code = `export class Example {
      static run(iterable, choose, report, saved) { ${implementation} return null; }
      static intact(value) { return value + 1; }
    }`;
    const input = join(directory, name + '.js');
    writeFileSync(input, code);
    const source = disassembler && (await import('data:text/javascript,' + encodeURIComponent(code))).Example;
    for (const level of [0, 2]) {
      const output = join(directory, `${name}-O${level}`);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js',
        '--target-api-version=18', `--opt-level=${level}`, `--output=${abc}`, input]);
      if (disassembler) {
        const assembly = output + '.pa';
        execFileSync(disassembler, ['--verbose', abc, assembly]);
        checkReentry(readFileSync(assembly, 'utf8'), source.run, name, level);
      }
      execFileSync(structure, [abc, output, '--value-source']);
      const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const [record] = manifest.records.filter(entry => entry.source_status !== 2);
      const label = `${name} O${level}`;
      assert.equal(record.source_complete, true, label);
      assert.equal(record.source_omitted_members, undefined, label);
      const file = join(output, record.source);
      if (ark) {
        assert.equal(record.source_language, 'arkts', label);
        assert.match(file, /\.ets$/);
        assert.match(readFileSync(file, 'utf8'), /for \([^)]* of /);
        checkArkSource(file, output, source?.run, name);
      } else {
        const {Example} = await import(pathToFileURL(file));
        for (const value of [0, -7, 40]) assert.equal(Example.intact(value), value + 1, label);
        const saved = {};
        assert.equal(Example.run([3], x => x === 3, assert.fail, saved), saved, label);
      }
      const method = methodOf(output, record);
      if (completionProbe && ark) {
        const raw = execFileSync(completionProbe, [abc, String(method), '--mixed-advance'], {encoding: 'utf8'});
        assert.match(raw, /verified mixed advance pc=\d+/, label);
      }
      if (completionProbe && name === 'inner-return') {
        for (const input of ['parameter', 'literal']) {
          const changed = execFileSync(completionProbe, [abc, String(method), `--mixed-advance-${input}`], {encoding: 'utf8'});
          assert.match(changed, /verified foreign advance input/, `${label} ${input}`);
        }
        const performance = spawnSync(structure, [abc, output + '-performance', '--value-source',
          '--performance-method', String(method)], {encoding: 'utf8'});
        assert.equal(performance.status, 0, label);
        const receipt = performance.stderr.trim().split('\n').map(line => JSON.parse(line))
          .find(row => row.method_performance === method);
        assert.ok(receipt, label);
        assert.equal(receipt.source_status, 'complete', label);
        assert.equal(receipt.samples.filter(sample => sample.phase === 'close_solve' && !sample.verification).length, 1, label);
      }
    }
  }
  if (completionProbe) {
    const input = join(directory, 'separate-handlers.js');
    writeFileSync(input, `export class Example {
      static run(iterable, choose, report, saved) {
        for (const x of iterable) {
          try { if (choose(x)) break; } catch (error) { report(x, error); }
          try { if (choose(x)) return saved; } catch (error) { report(x, error); }
        }
        return null;
      }
      static intact(value) { return value + 1; }
    }`);
    for (const level of [0, 2]) {
      const output = join(directory, `separate-handlers-O${level}`);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js',
        '--target-api-version=18', `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(structure, [abc, output, '--value-source']);
      const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const [record] = manifest.records.filter(entry => entry.source_status !== 2);
      assert.equal(record.source_complete, true, `separate handlers O${level}`);
      assert.equal(record.source_language, 'arkts', `separate handlers O${level}`);
      checkArkSource(join(output, record.source), output);
      const method = methodOf(output, record);
      const raw = execFileSync(completionProbe, [abc, String(method), '--stale-mixed-advance'], {encoding: 'utf8'});
      assert.match(raw, /verified stale advance input/, `separate handlers O${level}`);
    }
    for (const count of [2, 3]) {
      const loops = ['a', 'b', 'a'].slice(0, count).map(iterable =>
        `for (const x of ${iterable}) { ${cases[0].body} }`).join('\n');
      const input = join(directory, `sibling-iterators-${count}.js`);
      writeFileSync(input, `export class Example {
        static run(a, b, choose, report, saved) { ${loops} return null; }
        static intact(value) { return value + 1; }
      }`);
      for (const level of [0, 2]) {
        const output = join(directory, `sibling-iterators-${count}-O${level}`);
        const abc = output + '.abc';
        execFileSync(compiler, ['--module', '--merge-abc', '--extension=js',
          '--target-api-version=18', `--opt-level=${level}`, `--output=${abc}`, input]);
        execFileSync(structure, [abc, output, '--value-source']);
        const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
        const [record] = manifest.records.filter(entry => entry.source_status !== 2);
        const label = `sibling-iterators-${count} O${level}`;
        const method = methodOf(output, record);
        const raw = execFileSync(completionProbe, [abc, String(method), '--mixed-advance'], {encoding: 'utf8'});
        const pcs = [...raw.matchAll(/verified mixed advance pc=(\d+)/g)].map(match => Number(match[1]));
        assert.equal(new Set(pcs).size, count, label);

      }
    }
  }
} finally {
  rmSync(directory, {recursive: true, force: true});
}
