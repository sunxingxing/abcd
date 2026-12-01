import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [structure, compiler, directory = tmpdir()] = process.argv.slice(2);
const root = mkdtempSync(join(directory, 'abcd-nested-copy-arms-'));
const cases = [
  {name: 'direct'},
  {name: 'retained-input', hasPhi: true},
  {name: 'async', hasPhi: true, async: true},
  {name: 'catch-member', hasPhi: true, async: true, catchMember: true},
  {name: 'four-paths', hasPhi: true, async: true, deep: true},
  {name: 'copy-free', hasPhi: true, async: true, catchMember: true, copyFree: true},
  {name: 'normal-observation', hasPhi: true, async: true, catchMember: true, normalRead: true},
];
const inputs = [null, undefined, 0, '', false, NaN, 'present', {id: 7}];

function fixture(test) {
  const value = test.hasPhi ? 'choose ? left : right' : 'left';
  const fallback = test.deep ? 'value === false ? (saved = "false", value) : value' : 'value';
  const argument = test.copyFree ? 'value ?? otherwise' :
    `value === null ? otherwise : (saved = value, value === undefined ? otherwise : ${fallback})`;
  const handler = test.catchMember ? 'audit.emit(saved ?? otherwise, error)' : 'audit(saved, error)';
  return `export ${test.async ? 'async ' : ''}function run(receiver, left, right, choose, otherwise, audit) {
  let saved = "early";
  const value = ${value};
  try {
    return receiver.action(left, right, ${argument}${test.normalRead ? ', saved' : ''});
  } catch (error) {
    return ${handler};
  }
}`;
}

async function observe(run, value, choose, fault) {
  const events = [];
  const failure = {origin: fault};
  const receiver = {
    get action() {
      events.push(['get', this === receiver]);
      if (fault === 'get') throw failure;
      return function (...args) {
        events.push(['call', this === receiver, ...args]);
        if (fault === 'call') throw failure;
        return args;
      };
    },
  };
  const audit = function (saved, error) {
    events.push(['audit', saved, error === failure]);
    return [saved, error.origin];
  };
  audit.emit = function (saved, error) {
    events.push(['audit.emit', this === audit, saved, error === failure]);
    if (fault === 'audit') throw failure;
    return [saved, error.origin];
  };
  try {
    const result = await run(receiver, value, 'other', choose, 'fallback', audit);
    return {events, result};
  } catch (error) {
    return {events, failure: error.origin, sameError: error === failure};
  }
}

function stagedFixture({earlier, cleanup, nestedCatch, consumer}) {
  const call = key => `api.wrap(enums.Group.subgroup.${key}, candidate?.read(enums.Group.subgroup.${key}))`;
  const write = (slot, key) => {
    if (consumer === 'return') return `return ${call(key)};`;
    if (consumer === 'method') return `sink.write("${slot}", ${call(key)});`;
    return `sink.${slot} = ${call(key)};`;
  };
  const body = `try {
    const candidate = get();
    saved = candidate?.state?.position;
    ${earlier ? write('first', 'A') : ''}
    ${write('second', 'B')}
  } catch (error) { report(error, saved); }`;
  const handler = nestedCatch ? 'catch (error) { report(error, saved); }' : '';
  const wrapped = cleanup ?
    `try { ${body} } ${handler} finally { sink.cleanup = saved ? saved.position : null; }` : body;
  return `import {api, enums} from "./state.js";
export function action(get, sink, report) {
  let saved = null;
  ${wrapped}
  return saved;
}`;
}

function observeStages(action, reset, present, faults) {
  const events = [];
  const failures = new Map(faults.map(key => [key, {key}]));
  function observe(key, ...details) {
    events.push([key, ...details]);
    if (failures.has(key)) throw failures.get(key);
  }
  const saved = {
    label: 'position',
    get position() { observe('cleanup-value'); return 23; },
  };
  const state = {get position() { observe('position'); return saved; }};
  const candidate = {
    get state() { observe('state', this === candidate); return state; },
    get read() {
      observe('read-get', this === candidate);
      return function (key) { observe('read', this === candidate, key); return key + 21; };
    },
  };
  const api = {
    get wrap() {
      observe('wrap-get', this === api);
      return function (one, two) { observe('wrap', this === api, one, two); return [one, two]; };
    },
  };
  const values = {
    get A() { observe('enum-a'); return 5; },
    get B() { observe('enum-b'); return 7; },
  };
  const group = {get subgroup() { observe('subgroup'); return values; }};
  const enums = {get Group() { observe('group'); return group; }};
  const sink = {
    set first(value) { observe('first', this === sink, value); },
    set second(value) { observe('second', this === sink, value); },
    set cleanup(value) { observe('cleanup', this === sink, value); },
    get write() {
      observe('write-get', this === sink);
      return function (slot, value) { observe(slot, this === sink, value); };
    },
  };
  function get() { observe('get'); return present === 'object' ? candidate : present; }
  function report(error, snapshot) {
    observe('report', error.key, failures.get(error.key) === error,
      snapshot === saved ? saved.label : snapshot);
  }
  reset(api, enums);
  try {
    const value = action(get, sink, report);
    return {events, result: value === saved ? saved.label : value};
  } catch (error) {
    return {events, thrown: [error.key, failures.get(error.key) === error]};
  }
}

async function stagedReferences() {
  const options = [
    {name: 'setter', consumer: 'setter'},
    {name: 'siblings', earlier: true, consumer: 'setter'},
    {name: 'cleanup', earlier: true, cleanup: true, nestedCatch: true, consumer: 'setter'},
    {name: 'return', consumer: 'return'},
    {name: 'nested-invocation', earlier: true, cleanup: true, consumer: 'method'},
  ];
  const faults = [[], ['get'], ['state'], ['position'], ['wrap-get'], ['group'], ['subgroup'],
    ['enum-a'], ['enum-b'], ['read-get'], ['read'], ['wrap'], ['first'], ['second'],
    ['cleanup-value'], ['cleanup'], ['read', 'report'], ['second', 'report'], ['second', 'cleanup']];
  const state = 'export let api, enums; export function reset(a, e) {api = a; enums = e;}';
  const dependency = join(root, 'state.js');
  writeFileSync(join(root, 'package.json'), '{"type":"module"}');
  writeFileSync(dependency, state);
  const load = filename => import(pathToFileURL(filename));
  const reset = (await load(dependency)).reset;
  let comparisons = 0;
  for (const optionsForCase of options) {
    const {name} = optionsForCase;
    const source = join(root, 'staged-' + name + '.js');
    writeFileSync(source, stagedFixture(optionsForCase));
    const {action: original} = await load(source);
    for (const level of [0, 2]) {
      const label = `staged-${name}-O${level}`;
      const abc = join(root, label + '.abc');
      const output = join(root, label);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=12',
        '--target-api-sub-version=beta3', `--opt-level=${level}`, `--output=${abc}`, source]);
      execFileSync(structure, [abc, output, '--debug-artifacts', '--workers', '8', '--value-source']);
      const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const records = manifest.records.filter(record => record.source_status !== 2);
      assert.equal(records.length, 1, label);
      const [record] = records;
      assert.equal(record.source_complete, true, label);
      const emitted = join(output, record.source);
      writeFileSync(join(output, 'sources', 'package.json'), '{"type":"module"}');
      const emittedDependency = join(output, 'sources', 'state.js');
      writeFileSync(emittedDependency, state);
      const {action: recovered} = await load(emitted);
      const emittedReset = (await load(emittedDependency)).reset;
      for (const present of [null, undefined, 'object']) {
        for (const failure of faults) {
          assert.deepEqual(observeStages(recovered, emittedReset, present, failure),
            observeStages(original, reset, present, failure), `${label} ${present} ${failure}`);
          comparisons++;
        }
      }
    }
  }
  return comparisons;
}

let comparisons = 0;
try {
  for (const test of cases) {
    const code = fixture(test);
    const source = join(root, test.name + '.js');
    writeFileSync(source, code);
    const original = (await import('data:text/javascript,' + encodeURIComponent(code))).run;
    for (const level of [0, 2]) {
      const label = `${test.name}-O${level}`;
      const abc = join(root, label + '.abc');
      const output = join(root, label);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=24',
        `--opt-level=${level}`, `--output=${abc}`, source]);
      execFileSync(structure, [abc, output, '--debug-artifacts', '--workers', '8', '--value-source']);
      const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const records = manifest.records.filter(record => record.source_status !== 2);
      assert.equal(records.length, 1, label);
      const [record] = records;
      // Two ordinary downstream argument uses do not become exception-only.
      // If a later implementation proves both, still check their behavior.
      if (test.normalRead && !record.source_complete) {
        assert(record.source_failure?.call_reference, label);
        continue;
      }
      assert.equal(record.source_complete, true, label);
      const emitted = join(output, record.source);
      execFileSync(process.execPath, ['--check', emitted]);
      const recovered = (await import(pathToFileURL(emitted))).run;
      for (const value of inputs) {
        for (const choose of [false, true]) {
          for (const fault of ['normal', 'get', 'call', 'audit']) {
            assert.deepEqual(await observe(recovered, value, choose, fault),
              await observe(original, value, choose, fault), label);
            comparisons++;
          }
        }
      }
    }
  }
  comparisons += await stagedReferences();
} finally {
  rmSync(root, {recursive: true, force: true});
}
console.log(JSON.stringify({comparisons}));
