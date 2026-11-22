import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';
import {checkReentry} from './for_of_close_reentry_oracle.mjs';

const [structure, compiler, disassembler] = process.argv.slice(2);
const directory = mkdtempSync(join(tmpdir(), 'abcd-close-reentry-'));
const cases = [
  {name: 'inner-return', body: 'try { if (choose(x)) return saved; } catch (error) { report(x, error); }'},
  {name: 'inner-break', body: 'try { if (choose(x)) break; } catch (error) { report(x, error); }'},
  {name: 'inner-continue', body: 'try { if (choose(x)) return saved; } catch (error) { report(x, error); continue; }'},
  {name: 'nested-handlers', body: 'try { try { if (choose(x)) return saved; } catch (e) { report(x, e); } } catch (e) { report(x, e); }'},
  {name: 'plain-return', complete: true, body: 'if (choose(x)) return saved;'},
  {name: 'outer-handler', complete: true, outer: true, body: 'if (choose(x)) return saved;'},
];

try {
  for (const {name, body, complete = false, outer = false} of cases) {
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
      assert.equal(record.source_complete, complete, label);
      const path = complete ? record.source : record.incomplete_source;
      assert.ok(path, JSON.stringify(record.source_failure));
      const file = join(output, path);
      const printed = readFileSync(file, 'utf8');
      const {Example} = await import(pathToFileURL(file));
      for (const value of [0, -7, 40]) assert.equal(Example.intact(value), value + 1, label);
      if (complete) {
        assert.equal(record.source_omitted_members, undefined, label);
        const saved = {};
        assert.equal(Example.run([3], x => x === 3, assert.fail, saved), saved, label);
        continue;
      }
      assert.equal(record.executable, false, label);
      assert.match(printed, /INCOMPLETE/);
      assert.match(printed, /UNRECOVERED class member/);
      assert.equal(typeof Example.run, 'undefined', label);
      const [gap] = record.source_omitted_members;
      assert.equal(record.source_omitted_members.length, 1, label);
      assert.equal(gap.causes.at(-1).domain, 'abcd::source::CloseEntryError', label);
      assert.equal(gap.causes.at(-1).value, 11, label);  // kAdvanceIdentity
      assert.equal(gap.protocol_location.pc, gap.pc, label);
      assert.notEqual(gap.exception_region.body_pc, gap.pc, label);
    }
  }
} finally {
  rmSync(directory, {recursive: true, force: true});
}
