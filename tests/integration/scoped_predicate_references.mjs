import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';
const [structure, compiler, build] = process.argv.slice(2);
const root = mkdtempSync(join(build, 'abcd-scoped-predicates-'));
const left = '(host.enabled ? (!host.primary || host.primary.setting === undefined || host.primary.setting) : flag.first)';
const right = "(flag.second && (host.parameters.options.policy === undefined || host.parameters.options.policy || host.parameters.options.policy === 'allow'))";
const compound = `${left} && host.override && ${right} ? options.first : options.second`;
const savedCalls = "host.enabled && (flag.first || options.test(host.a ?? '') || options.test(host.b ?? ''))";
const cases = [
  {label: 'selected-call-suffix', input: "host.enabled && (flag.first || options.test(host.a ?? ''))", suffix: true},
  {label: 'selected-call-suffix-chain', input: savedCalls, suffix: true},
  {label: 'literal-call-suffix-chain', input: "host.enabled && (flag.first || ['all','self'].includes(host.a ?? '') || ['all','self'].includes(host.b ?? ''))", suffix: true},
  {label: 'nested-or', input: 'host.a ? host.b || host.c || host.d : flag.first'},
  {label: 'nested-comparison', input: 'host.a ? !host.b || host.c === undefined || host.d : flag.first'},
  {label: 'scoped-compound', input: compound, mayRefuse: [0]},
  {label: 'captured-compound', input: compound, captured: true, mayRefuse: [0]},
  {label: 'previous-direct', input: 'host.a ? host.b || host.c : flag.first'},
  {label: 'explicit-catch', input: compound, caught: true, mayRefuse: [0, 2]},
];
const values = [undefined, null, false, 0, 2, -3, '', 'yes', NaN];
const faults = ['none', 'callee', 'a', 'b', 'c', 'd', 'enabled', 'primary', 'setting',
  'parameters', 'policy', 'flag.first', 'flag.second', 'options.first', 'options.second', 'invoke', 'replace'];
let comparisons = 0;

function source(fixture) {
  const invoke = `return receiver.run(${fixture.input});`;
  const statement = fixture.caught ? `try { ${invoke} } catch (error) { return error; }` : invoke;
  return fixture.captured ?
    `export function run(host) { return function execute(receiver, flag, options) { ${statement} }; }` :
    `export function run(receiver, host, flag, options) { ${statement} }`;
}

function observe(run, fixture, state, fault) {
  const trace = [];
  const token = {};
  const receiver = {};
  let reads = 0;
  let replaced = false;
  const event = name => {
    trace.push(name);
    if (fault === name) throw token;
    if (fault === 'replace' && name !== 'callee' && name !== 'invoke' && !replaced) {
      replaced = true;
      Object.defineProperty(receiver, 'run', {value() { throw new Error('member was read again'); }});
    }
  };
  const property = (owner, key, get, name = key) =>
    Object.defineProperty(owner, key, {configurable: true, get() { event(name); return get(); }});
  const constant = v => () => v;
  const value = (n, stride) => values[(Math.floor(state / stride) + n) % values.length];
  property(receiver, 'run', () => function (input) {
    event('invoke');
    trace.push(this === receiver);
    return input;
  }, 'callee');
  const [host, primary, parameters, nested, flag, options] = Array.from({length: 6}, () => ({}));
  property(host, 'enabled', constant(state % 2 === 0));
  property(host, 'primary', constant(state % 3 ? primary : null));
  property(primary, 'setting', () => value(reads++, 2));
  property(host, 'override', constant(value(0, 5)));
  property(host, 'parameters', constant(parameters));
  property(parameters, 'options', constant(nested));
  property(nested, 'policy', () => state % 5 === 0 ? 'allow' : value(reads++, 3));
  property(flag, 'first', constant(value(0, 8)), 'flag.first');
  property(flag, 'second', constant(state % 4 !== 0), 'flag.second');
  property(options, 'first', constant('chosen-first'), 'options.first');
  property(options, 'second', constant('chosen-second'), 'options.second');
  property(options, 'test', () => function (input) {
    event('inner-call');
    trace.push(this === options, input);
    return state % 7 === 0 || input === 'yes';
  }, 'inner-get');
  property(host, 'a', () => {
    if (fault === 'replace-inner') {
      Object.defineProperty(options, 'test', {value() { event('replacement-call'); return 'replacement'; }});
    }
    return state % 3 ? value(0, 4) : null;
  });
  property(host, 'b', constant(value(0, 2)));
  property(host, 'c', constant(value(0, 3)));
  property(host, 'd', constant(value(0, 1)));
  try {
    const result = fixture.captured ? run(host)(receiver, flag, options) : run(receiver, host, flag, options);
    return {trace, result: result === token ? 'caught' : result};
  } catch (error) {
    return {trace, failure: error === token ? 'thrown' : error.constructor.name};
  }
}

try {
  for (const fixture of cases) {
    const code = source(fixture);
    const file = join(root, fixture.label + '.js');
    writeFileSync(file, code);
    const original = (await import('data:text/javascript,' + encodeURIComponent(code))).run;
    for (const level of [0, 2]) {
      const label = `${fixture.label}-O${level}`;
      const abc = join(root, label + '.abc');
      const output = join(root, label);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', `--target-api-version=${fixture.suffix ? 18 : 12}`,
        `--opt-level=${level}`, `--output=${abc}`, file]);
      execFileSync(structure, [abc, output, '--debug-artifacts', '--workers', '8', '--value-source']);
      const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const records = manifest.records.filter(row => row.source_status !== 2);
      assert.equal(records.length, 1, label);
      const [record] = records;
      if (!record.source_complete && fixture.mayRefuse?.includes(level)) {
        assert(record.source_failure?.call_reference, label);
        continue;
      }
      assert.equal(record.source_complete, true, label);
      const path = join(output, record.source);
      execFileSync(process.execPath, ['--check', path]);
      const recovered = (await import(pathToFileURL(path))).run;
      for (let state = 0; state < 48; state++) {
        for (const fault of fixture.suffix ? [...faults, 'inner-get', 'inner-call', 'replace-inner'] : faults) {
          assert.deepEqual(observe(recovered, fixture, state, fault), observe(original, fixture, state, fault),
            `${label}/${state}/${fault}`);
          comparisons++;
        }
      }
    }
  }
} finally {
  rmSync(root, {recursive: true, force: true});
}
console.log(JSON.stringify({comparisons}));
