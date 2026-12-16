// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';
import vm from 'node:vm';

const [engine, compiler, buildDirectory] = process.argv.slice(2);
const names = ['Reporter', 'Serializer', 'ErrorCode'];
const imports = "import { Reporter, Serializer, ErrorCode } from './dependencies.js';";
const selected = 'Array.isArray(config) ? "array" : (config?.bundleName ?? "")';
const report = `Reporter.reportError(${selected}, target.request.name, Reporter.logStringify(config),
  ErrorCode.SYSTEM_INTERNAL_ERROR, Serializer.stringify(error));
  reject(ErrorCode.SYSTEM_INTERNAL_ERROR);`;
const caught = body => `try { target.fail(); } catch (error) { ${body} }`;
const fixtures = {
  catch: `export function run(config, target, reject) { ${caught(report)} }`,
  'nested-catch': `export function run(config, target, reject) {
    try { ${caught(report)} } catch (error) { return error; }
  }`,
  lexical: `export function run(initial, target, reject) {
    let config = initial;
    target.replace = value => { config = value; };
    return () => { ${caught(report)} };
  }`,
  async: `export async function run(config, target, reject) {
    try { await target.fail(); } catch (error) { ${report} }
  }`,
  direct: `export function run(config, target, reject, error) { ${report} }`,
  'split-observation': `export function run(config, target, reject) {
    ${caught(`let name = config?.bundleName;
      if (name === null) target.request.name;
      ${report.replace(selected, 'name === undefined ? target.defaultName : name')}`)}
  }`,
};

async function observe(source, form, shape, advance, failureAt) {
  const sentinel = new Error('sentinel');
  const caught = new Error('caught');
  const events = [];
  const update = (updateName, value) => deps.setExport(updateName, value);
  const show = value => value === caught ? 'caught' : value === sentinel ? 'sentinel' :
    value === undefined ? 'undefined' : typeof value === 'symbol' ? String(value) :
      Array.isArray(value) ? 'array' : value && typeof value === 'object' ? 'object' : value;
  const log = (...event) => {
    events.push(event.map(show));
    if (events.length === failureAt) throw sentinel;
  };
  let replaced = false;
  function util(label) {
    const value = {
      get reportError() {
        log('read-report', label);
        return function (...args) { log('call-report', label, this === value, ...args); return 'reported'; };
      },
      get logStringify() {
        log('read-description', label);
        return function (argument) { log('call-description', label, this === value, argument); return 'description'; };
      },
    };
    return value;
  }
  const nextUtil = util('next');
  const configObject = {get bundleName() { log('read-bundle'); return shape === 'null-bundle' ? null :
    shape === 'false-bundle' ? false : shape === 'undefined-bundle' ? undefined : 'bundle'; }};
  const config = shape === 'array' ? [] : shape === 'null' ? null : shape === 'undefined' ? undefined : configObject;
  const second = {get bundleName() { log('read-new-bundle'); return 'new-bundle'; }};
  const req = {get name() { log('read-name'); return 'name'; }};
  const target = {
    get fail() {
      log('read-fail');
      return function () {
        log('call-fail', this === target);
        if (form === 'async') return {get then() {
          log('read-then');
          return function (_resolve, reject) { log('call-then'); reject(caught); };
        }};
        throw caught;
      };
    },
    get request() { log('read-request'); return req; },
    get defaultName() { log('read-default'); return 'default'; },
  };
  const stringifier = {get stringify() {
    log('read-stringify');
    return function (value) { log('call-stringify', this === stringifier, value); return 'serialized'; };
  }};
  const code = {get SYSTEM_INTERNAL_ERROR() {
    log('read-code', replaced);
    return replaced ? 16 : 8;
  }};
  const array = {
    get isArray() {
      log('read-array');
      return function (value) {
        log('call-array', this === array, value);
        if (advance) {
          replaced = true;
          update('Reporter', nextUtil);
          if (form === 'lexical') target.replace(second);
        }
        return Array.isArray(value);
      };
    },
  };
  const context = vm.createContext({Array: array});
  const firstUtil = util('first');
  const deps = new vm.SyntheticModule(names, function () {
    for (const [index, value] of [firstUtil, stringifier, code].entries()) this.setExport(names[index], value);
  }, {context});
  const module = new vm.SourceTextModule(source, {context});
  await module.link(() => deps);
  await module.evaluate();
  const reject = value => log('reject', value);
  try {
    const output = module.namespace.run(config, target, reject, caught);
    return [events, 'returned', show(await (form === 'lexical' ? output() : output))];
  } catch (error) {
    return [events, 'threw', error instanceof Error ? show(error) : error?.name];
  }
}

async function observePredicateReference(source, left, shape, replace, failureAt) {
  const events = [];
  const fault = Symbol('fault');
  function event(name, value) {
    events.push(name);
    if (events.length === failureAt) throw fault;
    return value;
  }
  function matcher(name, result) {
    const owner = {get matches() {
      return event(`read:${name}`, function (value) {
        assert.equal(this, owner);
        return event([`call:${name}`, value], result);
      });
    }};
    return owner;
  }
  const profile = matcher('first', left), other = matcher('second', true);
  const accounts = {
    get profile() { return event('first receiver', profile); },
    get other() { return event('second receiver', other); },
  };
  const log = {get info() {
    return event('read:outer', function (...args) {
      assert.equal(this, log);
      return event('call:outer', args);
    });
  }};
  const tags = {
    get ok() { return event('ok', 'ok'); },
    get bad() { return event('bad', 'bad'); },
  };
  let ownerReads = 0;
  const input = shape === 'null' ? null : {
    get id() {
      if (replace) Object.defineProperty(log, 'info', {value() { return event('replacement:outer'); }});
      return event('id', 1);
    },
    get owner() {
      if (++ownerReads === 2 && replace)
        Object.defineProperty(other, 'matches', {value() { return event('replacement:second'); }});
      return event('owner', shape === 'no-owner' ? null : {get kind() { return event('kind', false); }});
    },
    get payload() { return event('payload', {get name() { return event('name', 'tail'); }}); },
  };
  const context = vm.createContext();
  const deps = new vm.SyntheticModule(['log', 'accounts', 'tags'], function () {
    for (const [name, value] of Object.entries({log, accounts, tags})) this.setExport(name, value);
  }, {context});
  const module = new vm.SourceTextModule(source, {context});
  await module.link(() => deps);
  await module.evaluate();
  const result = module.namespace.run(input, error => {
    assert.equal(error, fault);
    events.push('caught');
    return 'caught';
  });
  return {events, result};
}

async function checkConditionalReference(scratch) {
  let comparisons = 0;
  for (const [name, joinTests] of [['and', '&&'], ['or', '||']]) {
    const input = join(scratch, `composed-${name}.mjs`);
    const original = `import {log, accounts, tags} from "./dependencies.js";
      export function run(x, caught) {
        try {
          return log.info(x?.id, (accounts.profile.matches(x?.owner?.kind ?? "") ${joinTests}
            accounts.other.matches(x?.owner?.kind ?? "")) ? tags.ok : tags.bad, x?.payload?.name ?? "");
        } catch (error) { return caught(error); }
      }`;
    writeFileSync(input, original);
    for (const level of [0, 1, 2]) {
      const output = join(scratch, `composed-${name}-O${level}`);
      const abc = `${output}.abc`;
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js',
        `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--debug-artifacts', '--workers', '8']);
      const records = JSON.parse(readFileSync(join(output, 'manifest.json'))).records;
      const record = records.find(row => row.source_status !== 2);
      assert.equal(record.source_status, 0, JSON.stringify(record.source_failure));
      const recovered = readFileSync(join(output, record.source), 'utf8');
      for (const left of [false, true]) for (const shape of ['null', 'no-owner', 'present']) {
        for (const replace of [false, true]) {
          const reference = await observePredicateReference(original, left, shape, replace, 0);
          const skipped = name === 'and' ? !left : left;
          assert.equal(reference.events.includes('read:second'), !skipped);
          for (let fault = 0; fault <= reference.events.length; ++fault) {
            const args = [left, shape, replace, fault];
            assert.deepEqual(await observePredicateReference(recovered, ...args),
              await observePredicateReference(original, ...args), `${name}/O${level}/${args}`);
            ++comparisons;
          }
        }
      }
    }
  }
  return comparisons;
}

async function checkCatchAnchors(scratch) {
  const selection = 'arg?.routeInfo && Object.keys(arg?.routeInfo).length !== 0';
  const read = `const selected = (${selection}) ?? false; return hooks.body(selected);`;
  const predicate = 'if (hooks.ready && (!arg.routeInfo || Object.keys(arg?.routeInfo).length === 0)) return hooks.body(true); return hooks.body(false);';
  const forms = {
    protected: `try { ${read} } catch (error) { return hooks.outer(error); }`,
    nested: `try { try { ${read} } catch (error) { return hooks.inner(error); } }
      catch (error) { return hooks.outer(error); }`,
    outside: `let selected; try { selected = ${selection}; }
      catch (error) { return hooks.outer(error); } return hooks.body(selected ?? false);`,
    async: `hooks.before(arg); const selected = (${selection}) ?? false;
      if (!selected) hooks.skipped(); return hooks.body(await hooks.wait(selected));`,
    predicate,
    'predicate-catch': `try { ${predicate.replace('!arg.routeInfo', '(arg.routeInfo ? false : true)')} }
      catch (error) { return hooks.outer(error); }`,
  };
  async function load(text, intrinsics) {
    const module = new vm.SourceTextModule(text, {context: vm.createContext(intrinsics)});
    await module.link(() => assert.fail('unexpected import'));
    await module.evaluate();
    return module.namespace.run;
  }
  async function observe(text, shape, failure) {
    const events = [], fault = Symbol('fault');
    const event = (label, value) => {
      events.push(label);
      if (events.length === failure) throw fault;
      return value;
    };
    const describe = error => error === fault ? 'fault' : error?.name;
    const object = {get keys() {
      return event('keys:get', function (arg) {
        assert.equal(this, object);
        event('keys:call');
        return Object.keys(arg);
      });
    }};
    let reads = 0;
    const arg = shape === 'absent' ? null : {get routeInfo() {
      const value = shape === 'false' ? false : shape === 'empty' ? {} :
        shape === 'second-null' && reads === 1 ? null : {present: true};
      return event(`routeInfo:${++reads}`, value);
    }};
    const hooks = {
      get ready() { return event('ready', shape !== 'skip'); },
      before: () => event('before'),
      skipped: () => event('skipped'),
      wait: async value => event('wait', value),
      body: value => event(`body:${value}`, value),
      inner: error => event(`inner:${describe(error)}`, 'inner'),
      outer: error => event(`outer:${describe(error)}`, 'outer'),
    };
    const run = await load(text, {Object: object});
    try { return [events, 'return', await run(arg, hooks)]; }
    catch (error) { return [events, 'throw', describe(error)]; }
  }
  let comparisons = 0;
  for (const [form, body] of Object.entries(forms)) {
    const original = `export ${form === 'async' ? 'async ' : ''}function run(arg, hooks) { ${body} }`;
    const input = join(scratch, `anchor-${form}.mjs`);
    writeFileSync(input, original);
    for (const level of [0, 1, 2]) {
      const output = join(scratch, `anchor-${form}-O${level}`);
      const abc = `${output}.abc`;
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js',
        `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--debug-artifacts', '--workers', '8']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json')));
      const record = records.find(row => row.source_status !== 2);
      assert.equal(record.source_status, 0, JSON.stringify(record.source_failure));
      const recovered = readFileSync(join(output, record.source), 'utf8');
      const shapes = ['absent', 'false', 'empty', 'present', 'second-null'];
      if (form.startsWith('predicate')) shapes.push('skip');
      for (const shape of shapes) {
        const [events] = await observe(original, shape, 0);
        if (form.startsWith('predicate') && (shape === 'skip' || shape === 'false')) {
          assert.ok(!events.includes('keys:get'));
          assert.equal(events.includes('routeInfo:1'), shape !== 'skip');
        }
        for (let failure = 0; failure <= events.length; ++failure) {
          assert.deepEqual(await observe(recovered, shape, failure),
            await observe(original, shape, failure), `${form}/O${level}/${shape}/${failure}`);
          ++comparisons;
        }
      }
    }
  }
  return comparisons;
}

async function checkEarlierEagerArguments(scratch) {
  let comparisons = 0;
  for (const form of ['module', 'nested-catch', 'property', 'copy']) {
    const imported = form !== 'property';
    const right = imported ? 'Codes.ok' : 'out.codes.ok';
    const body = `const data = await load(input); ${form === 'copy' ? 'const copy = data;' : ''}
      out.save(${form === 'copy' ? 'copy' : 'data'}?.status === ${right}, input?.kind ?? 0);
      return data;`;
    const source = `${imported ? 'import {Codes} from "./codes.mjs";' : ''}
      export async function run(input, out, load) {
        ${form === 'nested-catch' ? `try { ${body} } catch (error) { return out.caught(error); }` : body}
      }`;
    async function observe(text, shape, replace, failure) {
      const events = [], fault = Symbol('fault');
      const record = (event, result) => {
        events.push(event);
        if (events.length === failure) throw fault;
        return result;
      };
      const codes = label => ({get ok() { return record(`right:${label}`, label === 'first' ? 1 : 2); }});
      let current = codes('first');
      const context = vm.createContext();
      const dependency = new vm.SyntheticModule(['Codes'], function () { this.setExport('Codes', current); }, {context});
      const module = new vm.SourceTextModule(text, {context});
      await module.link(() => dependency);
      await module.evaluate();
      const data = {get status() {
        if (replace) {
          current = codes('second');
          if (imported) dependency.setExport('Codes', current);
          Object.defineProperty(out, 'save', {value() { return record('replacement'); }});
        }
        return record('left', shape === 'different' ? 2 : 1);
      }};
      const input = shape === 'null' ? null : {get kind() { return record('later', shape === 'different' ? 0 : 4); }};
      const out = {
        get codes() { return record('read:codes', current); },
        get save() { return record('read:save', function (...args) {
          assert.equal(this, out);
          record(['save', ...args]);
        }); },
        caught(error) { return record(['caught', error === fault ? 'fault' : error.name], 'handled'); },
      };
      const load = async value => record(value === null ? 'load:null' : 'load', shape === 'null' ? null : data);
      try {
        const result = await module.namespace.run(input, out, load);
        return [events, result === data ? 'data' : result];
      } catch (error) { return [events, error === fault ? 'fault' : error.name]; }
    }
    const input = join(scratch, `earlier-eager-${form}.mjs`);
    writeFileSync(input, source);
    for (const level of [0, 1, 2]) {
      const output = join(scratch, `earlier-eager-${form}-O${level}`);
      const abc = `${output}.abc`;
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js',
        `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--debug-artifacts', '--workers', '8']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json')));
      const record = records.find(row => row.source_status !== 2);
      assert.equal(record.source_status, 0, JSON.stringify(record.source_failure));
      const recovered = readFileSync(join(output, record.source), 'utf8');
      for (const shape of ['same', 'different', 'null']) for (const replace of [false, true]) {
        const [events] = await observe(source, shape, replace, 0);
        assert.ok(events.includes(replace && shape !== 'null' ? 'right:second' : 'right:first'));
        assert.ok(!events.includes('replacement'));
        for (let failure = 0; failure <= events.length; ++failure) {
          assert.deepEqual(await observe(recovered, shape, replace, failure),
            await observe(source, shape, replace, failure), `${form}/O${level}/${shape}/${replace}/${failure}`);
          ++comparisons;
        }
      }
    }
    const hoisted = source.replace('out.save(', `const early = ${right}; out.save(`).replace(`=== ${right}`, '=== early');
    assert.notDeepEqual(await observe(hoisted, 'same', true, 0), await observe(source, 'same', true, 0));
  }
  return comparisons;
}

async function checkImmediatePredicateArguments(scratch) {
  async function observe(text, shape, failure, replace) {
    const events = [], fault = Symbol('fault');
    function event(name, value) {
      events.push(name);
      if (events.length === failure) throw fault;
      return value;
    }
    const uid = {
      get length() {
        if (replace) Object.defineProperty(hooks, 'info', {value: () => event('replacement')});
        return event('length', shape === 'null-length' ? null : shape === 'empty' ? 0 : 3);
      },
    };
    const data = shape === 'null' ? null : {
      get uid() { return event('uid', shape === 'missing' ? undefined : uid); },
    };
    const hooks = {
      load: async value => event('load', value),
      get info() { return event('read:info', function (tag, message) {
        assert.equal(this, hooks);
        return event(['info', tag, message], message);
      }); },
      get tag() { return event('tag', 'test'); },
      get yes() { return event('yes', 'yes'); },
      get no() { return event('no', 'no'); },
      caught(error) {
        assert.equal(error, fault);
        events.push('caught');
        return 'caught';
      },
    };
    const module = new vm.SourceTextModule(text, {context: vm.createContext()});
    await module.link(() => assert.fail('unexpected import'));
    await module.evaluate();
    return [events, await module.namespace.run(data, hooks)];
  }
  let comparisons = 0;
  for (const [form, fallback] of [['literal', '0 > 0'], ['copy', '(n = 0) > (m = n)']]) {
    for (const suspended of [false, true]) {
      const original = `export ${suspended ? 'async ' : ''}function run(input, hooks) {
        try {
          const data = ${suspended ? 'await hooks.load(input)' : 'input'};
          ${form === 'copy' ? 'let n, m;' : ''}
          return hooks.info(hooks.tag, "size:" + ((data?.uid?.length ?? (${fallback})) ? hooks.yes : hooks.no) + "");
        } catch (error) { return hooks.caught(error); }
      }`;
      const input = join(scratch, `immediate-predicate-${form}-${suspended}.mjs`);
      writeFileSync(input, original);
      for (const level of [0, 1, 2]) {
        const output = `${input}-O${level}`, abc = `${output}.abc`;
        execFileSync(compiler, ['--module', '--merge-abc', '--extension=js',
          `--opt-level=${level}`, `--output=${abc}`, input]);
        execFileSync(engine, [abc, output, '--debug-artifacts', '--workers', '8']);
        const {records} = JSON.parse(readFileSync(join(output, 'manifest.json')));
        const record = records.find(row => row.source_status !== 2);
        assert.equal(record.source_status, 0, JSON.stringify(record.source_failure));
        const recovered = readFileSync(join(output, record.source), 'utf8');
        for (const shape of ['null', 'missing', 'null-length', 'empty', 'present']) {
          for (const replace of [false, true]) {
            const [events] = await observe(original, shape, 0, replace);
            for (let failure = 0; failure <= events.length; ++failure) {
              const args = [shape, failure, replace];
              assert.deepEqual(await observe(recovered, ...args), await observe(original, ...args),
                `${form}/${suspended ? 'async' : 'sync'}/O${level}/${args}`);
              ++comparisons;
            }
          }
        }
      }
    }
  }
  return comparisons;
}

const scratch = mkdtempSync(join(buildDirectory, 'abcd-phased-shared-test-prefix-'));
try {
  let comparisons = 0, sources = 0, mutations = 0;
  for (const optimization of [1, 2]) for (const [form, body] of Object.entries(fixtures)) {
    const original = imports + '\n' + body;
    const input = join(scratch, form + '.js');
    writeFileSync(input, original);
    for (const api of [12, 24]) {
      const output = join(scratch, `${form}-${api}-O${optimization}`);
      const apiOptions = [`--target-api-version=${api}`];
      if (api === 12) apiOptions.push('--target-api-sub-version=beta3');
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', ...apiOptions,
        `--opt-level=${optimization}`, `--output=${output}.abc`, input]);
      const log = execFileSync(engine, [output + '.abc', output, '--debug-artifacts', '--workers', '8'],
        {encoding: 'utf8'});
      const artifacts = JSON.parse(readFileSync(join(output, 'manifest.json')));
      const records = artifacts.records.filter(record => record.source_status !== 2);
      assert.equal(records.length, 1, log);
      const [record] = records;
      assert.equal(record.source_status, 0, JSON.stringify(record));
      const recovered = readFileSync(join(output, record.source), 'utf8');
      ++sources;
      for (const shape of ['array', 'null', 'undefined', 'null-bundle', 'false-bundle', 'undefined-bundle', 'normal']) {
        for (const advance of [false, true]) {
          const reference = await observe(original, form, shape, advance, 0);
          for (let failureAt = 0; failureAt <= reference[0].length; ++failureAt) {
            assert.deepEqual(await observe(recovered, form, shape, advance, failureAt),
              await observe(original, form, shape, advance, failureAt),
              `${form}/${api}/${shape}/${advance}/${failureAt}`);
            ++comparisons;
          }
        }
      }
    }
  }
  const original = imports + '\n' + fixtures.lexical;
  const hoisted = imports + '\n' + fixtures.lexical.replace(report,
    `const name = ${selected}; ${report.replace(selected, 'name')}`);
  const frozen = imports + '\n' + fixtures.lexical.replace(report,
    `const oldReporter = Reporter; ${report.replace('Reporter.logStringify', 'oldReporter.logStringify')}`);
  const losesReceiver = original.replace('Reporter.reportError(', '(0, Reporter.reportError)(');
  const expected = await observe(original, 'lexical', 'normal', true, 0);
  for (const mutant of [hoisted, frozen, losesReceiver]) {
    assert.notEqual(mutant, original);
    assert.notDeepEqual(await observe(mutant, 'lexical', 'normal', true, 0), expected);
    ++mutations;
  }
  const conditionalReferences = await checkConditionalReference(scratch);
  const catchAnchors = await checkCatchAnchors(scratch);
  const earlierEagerArguments = await checkEarlierEagerArguments(scratch);
  const immediatePredicateArguments = await checkImmediatePredicateArguments(scratch);
  console.log(JSON.stringify({sources, comparisons, mutations, conditionalReferences, catchAnchors,
    earlierEagerArguments, immediatePredicateArguments}));
} finally {
  rmSync(scratch, {recursive: true, force: true});
}
