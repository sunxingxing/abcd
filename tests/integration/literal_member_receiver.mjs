import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, compiler, build = tmpdir()] = process.argv.slice(2);
const directory = mkdtempSync(join(build, 'abcd-literal-member-receiver-'));

async function compareLiteralMemberReceivers() {
  const field = 'maker.make(input.flag ? {mode: "left"} : {mode: "right"})';
  const array = `[input.first, input.second, ${field}]`;
  const cases = {
    array: `return target.finish(${array}.complete('tail'));`,
    computed: `return target.finish(${array}[input.key]('tail'));`,
    object: `return target.finish(({first: input.first, second: input.second, item: ${field}}).complete('tail'));`,
    observed: `const saved = ${array}; return target.finish(saved.complete('tail'), saved);`,
  };
  const observe = (run, flag, replace, fault) => {
    const events = [];
    const marker = new Error(fault);
    const at = (name, value) => {
      events.push(name);
      if (name === fault) throw marker;
      return value;
    };
    let actualReceiver;
    const target = {get finish() {
      return at('outer lookup', function(value, extra) {
        assert.equal(this, target);
        if (extra) assert.equal(extra, actualReceiver);
        return at('outer invoke', value);
      });
    }};
    const input = {
      get first() {
        if (replace) Object.defineProperty(target, 'finish', {value: () => at('late lookup', 'late')});
        return at('first', 10);
      },
      get second() { return at('second', 20); },
      get flag() { return at('select', flag); },
      get key() { return at('member key', 'complete'); },
    };
    const maker = {get make() {
      return at('builder lookup', function(options) {
        assert.equal(this, maker);
        return at('builder invoke', options.mode);
      });
    }};
    Object.defineProperty(Object.prototype, 'complete', {configurable: true, get() {
      actualReceiver = this;
      return at('receiver lookup', function(tail) {
        assert.equal(this, actualReceiver);
        return at('receiver invoke', [Object.values(this), tail]);
      });
    }});
    try {
      return {events, value: run(target, input, maker)};
    } catch (error) {
      assert.equal(error, marker);
      return {events, thrown: fault};
    } finally {
      delete Object.prototype.complete;
    }
  };
  const load = async body => (await import(`data:text/javascript,${encodeURIComponent(body)}`)).run;
  const declaration = body => `export function run(target, input, maker) { ${body} }`;
  const originalOrder = await load(declaration(cases.array));
  const lateLookup = await load(declaration(`const saved = ${array}; return target.finish(saved.complete('tail'));`));
  assert.notDeepEqual(observe(originalOrder, true, true, ''), observe(lateLookup, true, true, ''));
  let comparisons = 0;
  for (const [name, body] of Object.entries(cases)) {
    const source = declaration(body);
    const original = await load(source);
    const input = join(directory, `literal-receiver-${name}.js`);
    writeFileSync(input, source);
    for (const level of [0, 2]) {
      const label = `literal-receiver-${name}-O${level}`;
      const output = join(directory, label);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--target-api-version=18',
        `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const row = records.find(record => record.source_status !== 2);
      assert.ok(row?.source_complete, `${label} ${JSON.stringify(row?.source_failure)}`);
      const recovered = (await import(pathToFileURL(join(output, row.source)))).run;
      for (const flag of [false, true]) for (const replace of [false, true]) {
        const expected = observe(original, flag, replace, '');
        for (const fault of ['', ...expected.events]) {
          assert.deepEqual(observe(recovered, flag, replace, fault), observe(original, flag, replace, fault),
            `${label}/${flag}/${replace}/${fault}`);
          ++comparisons;
        }
      }
    }
  }
  return comparisons;
}

try {
  const comparisons = await compareLiteralMemberReceivers();
  console.log(`Literal member receivers: ${comparisons} behavior comparisons passed`);
} finally {
  rmSync(directory, {recursive: true, force: true});
}
