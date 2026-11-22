import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [structure, semantic, compiler] = process.argv.slice(2);
const root = mkdtempSync(join(tmpdir(), 'abcd-close-liveout-'));
const bodies = {
  'continue-return': 'if (!choose(item)) continue; result = transform(item); return result;',
  'conditional-return': 'if (choose(item)) { result = transform(item); return result; }',
  'continue-break': 'if (!choose(item)) continue; result = transform(item); break;',
  'continue-throw': 'if (!choose(item)) continue; result = transform(item); throw result;',
  'loop-carried': 'if (choose(item)) { result = transform(item); continue; } return result;',
};

function trace(run, selected, failure) {
  const events = [];
  const step = name => {
    events.push(name);
    if (name === failure) throw name;
  };
  const iterable = {[Symbol.iterator]() {
    step('acquire');
    let index = 0;
    return {
      get next() {
        step('read next');
        return () => {
          step(`next ${index}`);
          const item = ++index;
          return {get done() { step(`done ${item}`); return item > 2; },
            get value() { step(`value ${item}`); return item; }};
        };
      },
      get return() {
        step('read return');
        return () => { step('close'); return {}; };
      },
    };
  }};
  const result = run(iterable, item => { step(`choose ${item}`); return item === selected; },
    item => { step(`transform ${item}`); return `saved ${item}`; },
    error => events.push(['caught', error]));
  return {events, result};
}

try {
  for (const [name, body] of Object.entries(bodies)) {
    for (const readsSavedValue of [false, true]) {
      const observed = readsSavedValue ? 'result' : 'error';
      const source = `export class Probe {
        static run(iterable, choose, transform, report) {
          let result = null;
          try { for (const item of iterable) { ${body} } }
          catch (error) { report(error); return ${observed}; }
          return result;
        }
      }`;
      const expected = (await import('data:text/javascript,' + encodeURIComponent(source))).Probe.run;
      const input = join(root, `${name}-${observed}.js`);
      writeFileSync(input, source);
      for (const level of [0, 2]) {
        const label = `${name}-${observed}-O${level}`;
        const output = join(root, label);
        const abc = output + '.abc';
        execFileSync(compiler, ['--module', '--merge-abc', '--extension=js',
          '--target-api-version=18', `--opt-level=${level}`, `--output=${abc}`, input]);
        execFileSync(structure, [abc, output, '--value-source']);
        const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
        const record = manifest.records.find(entry => entry.source_status !== 2);
        if (record.source_complete) {
          const {Probe} = await import(pathToFileURL(join(output, record.source)));
          for (const selected of [-1, 1, 2])
            for (const failure of [null, 'acquire', 'read next', 'next 0', 'next 1',
              'done 1', 'value 2', 'transform 1', 'read return', 'close'])
              assert.deepEqual(trace(Probe.run, selected, failure), trace(expected, selected, failure), label);
        } else {
          // A retained value must get past copy planning. If native exception
          // staging still refuses, report the original unplaced throw edge.
          assert.ok(readsSavedValue, `${label} ${JSON.stringify(record.source_failure)}`);
          const {method, tree} = record.source_failure;
          assert.ok(tree?.census && Number.isInteger(tree.location.edge),
            `${label} ${JSON.stringify(record.source_failure)}`);
          const instructions = execFileSync(semantic, [abc, String(method), '--instructions'], {encoding: 'utf8'})
            .trim().split('\n').map(line => JSON.parse(line));
          const instruction = instructions.find(item => item.pc === tree.location.pc);
          assert.ok(instruction?.exception_edge, `${label} ${JSON.stringify(tree.location)}`);
          // getiterator's snapshot already has a physical Before owner.
          const getIterator = 0x67;
          assert.notEqual(instruction.opcode, getIterator, label);
        }
      }
    }
  }
} finally {
  rmSync(root, {recursive: true, force: true});
}
