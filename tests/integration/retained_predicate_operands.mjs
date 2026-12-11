// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const [engine, compiler, build, mode] = process.argv.slice(2);
const directory = mkdtempSync(join(build, 'retained-predicate-'));
const recovery = {
  nullish: "('text:' + value?.detail) ?? fallback()",
  conditional: "(left() + value?.detail) === 'text:go' ? pass() : fallback()",
  logical: "(left() + value?.detail) || fallback()",
  explicit: "('text:' + (flag ? value.detail : undefined)) ?? fallback()",
  sibling: "(flag ? value.detail : undefined) + value?.name ? pass() : fallback()",
  siblingReversed: "value?.name + (flag ? value.detail : undefined) ? pass() : fallback()",
  siblingExplicit: "(flag ? value.detail : undefined) + (value == null ? undefined : value.name) ? pass() : fallback()",
  siblingOptional: "value?.detail + value?.name ? pass() : fallback()",
  optionalCallNullish: "value?.take?.() ?? fallback()",
  nestedOptionalCallNullish: "value?.[0]?.take?.() ?? fallback()",
  chainedLoose: "value?.present != undefined || value?.[left()] == 'default' || value?.name == 'name' || flag",
  chainedStrict: "value?.present !== undefined || value?.detail === 0 || value?.name === 'name' || flag",
};
const predicates = [
  ...Object.entries(recovery).flatMap(([name, argument]) =>
    ['try', 'catch'].map(route => ({name, route, argument, status: 0}))),
  ...[
    ['optionalCallResult', 'value.take?.()?.name ?? fallback()'],
    ['computedOptionalCallResult', 'value[left()]?.()?.name ?? fallback()'],
    ['nestedOptionalCallResult', 'value?.[0]?.take?.()?.name ?? fallback()'],
  ].map(([name, argument]) => ({name, route: 'try', argument, asyncResult: true, status: 0})),
  {
    name: 'before',
    route: 'try',
    declarations: "const retained = 'text:' + value?.detail;",
    argument: "retained === 'text:go' ? retained : fallback()",
    status: 0,
  },
  {
    name: 'independentReference',
    route: 'try',
    argument: 'flag ? value.detail : undefined',
    result: call => `${call}?.token ?? fallback()`,
    status: 0,
  },
  {
    name: 'observableSnapshot',
    route: 'try',
    declarations: 'let saved;',
    argument: "(saved = 'text:' + value?.detail) === 'text:go' ? saved : fallback()",
    snapshot: 'saved',
    status: 3,
  },
];
const references = [
  {
    name: 'retainedBeforeReference',
    route: 'try',
    beforeCall: 'const retained = value.detail || value.name;',
    argument: "'text:' + (retained ? false : true) + ''",
    status: 0,
  },
  {
    name: 'selectedInsideReference',
    route: 'try',
    argument: "'text:' + ((value.detail || value.name) ? false : true) + ''",
    status: 0,
  },
  {
    name: 'observableReferenceStages',
    route: 'try',
    declarations: "let stage = 'before';",
    beforeCall: "const retained = value.detail || value.name; stage = 'after';",
    argument: "'text:' + (retained ? false : true) + ''",
    snapshot: 'stage',
    status: 0,
  },
];
const sourceFor = ({route, declarations = '', beforeCall = '', argument, snapshot = 'undefined',
  result = call => call, asyncResult = false}) => {
  const invocation = result(`target.emit(first(), ${argument})`);
  const call = asyncResult ? `return (await ${invocation})?.args;` : `return ${invocation};`;
  const body = route === 'try'
    ? `try { ${beforeCall} ${call} } catch (error) { return outcome(error, ${snapshot}); }`
    : `try { side(); } catch (error) { ${call} } return 'no error';`;
  return `export ${asyncResult ? 'async ' : ''}function run(target, first, value, pass, fallback, left, side, outcome, flag) {
    ${declarations}
    ${body}
  }`;
};
const load = async source =>
  (await import(`data:text/javascript;base64,${Buffer.from(source).toString('base64')}`)).run;

async function observe(run, state, flag, fault, failSide) {
  const trace = [];
  const marker = new Error('injected error');
  const traceEvent = (name, result) => {
    trace.push(name);
    if (fault === name) throw marker;
    return result;
  };
  const target = {
    get emit() {
      return traceEvent('read emit', function (...args) {
        assert.equal(this, target);
        traceEvent('invoke emit');
        if (state === 'reject') return Promise.reject(marker);
        return state === 'undefined' ? undefined : {args, token: 'result'};
      });
    },
  };
  const first = () => {
    Object.defineProperty(target, 'emit', {
      value() { throw new Error('member read happened after the first argument'); },
    });
    return traceEvent('first argument', 'first');
  };
  const detail = state === 'numeric' ? 0 : { [Symbol.toPrimitive]() {
    return traceEvent('coerce detail', state === 'pass' ? 'go' : 'default');
  }};
  const take = receiver => traceEvent('read take',
    state === 'missing' ? undefined : state === 'notCallable' ? 0 : function () {
      assert.equal(this, receiver);
      const result = ['object', 'falseName'].includes(state) ? {get name() {
        return traceEvent('read returned name', state === 'falseName' ? false : 'returned');
      }} : state === 'fallback' ? null : state === 'numeric' ? 0 : 'taken';
      return traceEvent('invoke take', result);
    });
  const nested = { get take() { return take(this); } };
  const value = ['null', 'undefined'].includes(state)
    ? (state === 'null' ? null : undefined)
    : {
        get detail() { return traceEvent('read detail', detail); },
        get name() { return traceEvent('read name', 'name'); },
        get present() { return traceEvent('read present', state === 'pass' ? 0 : undefined); },
        get 'text:'() { return traceEvent('read computed', ['object', 'falseName'].includes(state) ? take(this) : detail); },
        get take() { return take(this); },
        get 0() { return traceEvent('read element', state === 'missing' && !flag ? null : nested); },
      };
  try {
    const result = await run(target, first, value,
      () => traceEvent('pass', 'pass'),
      () => traceEvent('fallback', 'fallback'),
      () => traceEvent('left', 'text:'),
      () => {
        trace.push('side');
        if (failSide) throw marker;
      },
      (error, saved) => {
        trace.push(['catch', error === marker, saved]);
        return 'caught';
      }, flag);
    return {trace, result};
  } catch (error) {
    return {trace, thrown: error === marker ? 'marker' : [error.name, error.message]};
  }
}

try {
  const table = mode === "reference" ? references : predicates;
  for (const shape of table) {
    const source = sourceFor(shape);
    const sourcePath = join(directory, `${shape.name}-${shape.route}.js`);
    writeFileSync(sourcePath, source);
    const original = await load(source);
    for (const opt of [0, 2]) {
      const name = `${shape.name}-${shape.route}-O${opt}`;
      const abc = join(directory, `${name}.abc`);
      const output = join(directory, name);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=24',
        `--opt-level=${opt}`, `--output=${abc}`, sourcePath]);
      execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      const failure = record.source_failure;
      assert.equal(record.source_status, shape.status, `${name} ${JSON.stringify(failure)}`);
      if (shape.status !== 0) {
        // A handler that observes the pre/post assignment needs a separate
        // source stage. The independent snapshot check is still binding.
        assert.equal(failure.call_reference.route.gate, 4, name);
        assert.deepEqual((await observe(original, 'pass', true, 'coerce detail', false)).trace.at(-1),
          ['catch', true, undefined]);
        assert.deepEqual((await observe(original, 'pass', true, 'invoke emit', false)).trace.at(-1),
          ['catch', true, 'text:go']);
        continue;
      }
      const recovered = await load(readFileSync(join(output, record.source)));
      const states = ['null', 'undefined', 'pass', 'fallback', 'numeric', 'missing'];
      const faults = ['', 'read emit', 'first argument', 'left', 'read detail', 'read name',
        'read present', 'read computed', 'coerce detail', 'pass', 'fallback', 'invoke emit',
        'read element', 'read take', 'invoke take'];
      if (shape.asyncResult) {
        states.push('object', 'falseName', 'notCallable', 'reject');
        faults.push('read returned name');
      }
      for (const state of states)
        for (const flag of [false, true])
          for (const fault of faults)
            for (const failSide of [false, true])
              assert.deepEqual(await observe(recovered, state, flag, fault, failSide),
                await observe(original, state, flag, fault, failSide),
                `${name} ${state} flag=${flag} fault=${fault} failSide=${failSide}`);
    }
  }
} finally {
  rmSync(directory, {recursive: true, force: true});
}
