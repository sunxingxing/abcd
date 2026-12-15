// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';

const hole = Symbol('Ark Hole');
const apply = Reflect.apply;
const isObject = value => value !== null && (typeof value === 'object' || typeof value === 'function');
const implicitParameters = 3; // Function, new.target and receiver precede the fixture's arguments.
// A few nested iterations through O2 register transport can exceed 1,000 steps.
const replayStepLimit = 10_000;

// Replay a fixture's SDK disassembly. The engine and the recovered
// source never supply the operations, exception intervals, or register reads.
function readMethod(assembly) {
  const method = assembly.match(/^\.function any [^\n]*[.#]run\([^\n]*\n([\s\S]*?)^}/m)?.[1];
  assert.ok(method, 'Missing fixture method in SDK disassembly');
  const labels = new Map(), code = [], handlers = [];
  const catchDirective = '.catchall ';
  for (const line of method.split('\n')) {
    const [statement, comment] = line.trim().split(/\s+# /, 2);
    if (statement.startsWith(catchDirective)) handlers.push(statement.slice(catchDirective.length).split(', '));
    else if (statement.endsWith(':')) labels.set(statement.slice(0, -1), code.length);
    else if (comment?.startsWith('offset: ')) {
      const [op, ...args] = statement.split(/[ ,]+/);
      code.push({op, args});
    }
  }
  const target = label => {
    assert.ok(labels.has(label), label);
    return labels.get(label);
  };
  // The pinned VM selects the first covering interval in table order.
  return {code, target, handlers: handlers.map(names => names.slice(0, 3).map(target))};
}

function replay({code, target, handlers}, args, calls) {
  const registers = new Map(args.map((value, i) => ['a' + (i + implicitParameters), value]));
  const read = slot => registers.get(slot);
  let acc, pc = 0;
  for (let steps = 0; steps < replayStepLimit; steps++) {
    const current = pc++;
    const {op, args: [x, y, z, w]} = code[current];
    try {
      switch (op) {
      case 'nop': break;
      case 'jmp': pc = target(x); break;
      case 'jeqz': if (!acc) pc = target(x); break;
      case 'jnez': if (acc) pc = target(x); break;
      case 'lda': acc = read(x); break;
      case 'sta': registers.set(x, acc); break;
      case 'mov': registers.set(x, read(y)); break;
      case 'ldundefined': acc = undefined; break;
      case 'ldnull': acc = null; break;
      case 'ldhole': acc = hole; break;
      case 'ldtrue': acc = true; break;
      case 'ldfalse': acc = false; break;
      case 'ldai': acc = Number.parseInt(x, 16); break;
      case 'eq': acc = equal(read(y), acc); break;
      case 'noteq': acc = !equal(read(y), acc); break;
      case 'stricteq': acc = read(y) === acc; break;
      case 'less': acc = read(y) < acc; break;
      case 'tonumeric':
        assert.equal(typeof acc, 'number'); // The fixture increments a numeric counter.
        break;
      case 'inc': ++acc; break;
      case 'istrue':
      case 'callruntime.istrue': acc = !!acc; break;
      case 'isfalse':
      case 'callruntime.isfalse': acc = !acc; break;
      case 'getiterator': {
        const method = acc[Symbol.iterator];
        acc = typeof method === 'function' ? apply(method, acc, []) : method;
        break;
      }
      case 'ldobjbyname': acc = acc[JSON.parse(y)]; break;
      case 'callthis0': calls.push({pc: current, callee: acc}); acc = apply(acc, read(y), []); break;
      case 'callthis1': calls.push({pc: current, callee: acc}); acc = apply(acc, read(y), [read(z)]); break;
      case 'callthis2': calls.push({pc: current, callee: acc}); acc = apply(acc, read(y), [read(z), read(w)]); break;
      case 'callarg0': acc = apply(acc, undefined, []); break;
      case 'callarg1': acc = apply(acc, undefined, [read(y)]); break;
      case 'callargs2': acc = apply(acc, undefined, [read(y), read(z)]); break;
      case 'throw.ifnotobject': if (!isObject(read(x))) throw new TypeError(); break;
      case 'throw': throw acc;
      case 'return': return acc;
      case 'returnundefined': return undefined;
      default: assert.fail('Unexpected fixture operation ' + op);
      }
    } catch (error) {
      if (error instanceof assert.AssertionError) throw error;
      const entry = handlers.find(([begin, end]) => begin <= current && current < end);
      if (!entry) throw error;
      pc = entry[2];
      acc = error;
    }
  }
  assert.fail('Fixture replay did not terminate');
}

export function sdkFixtureReplay(assembly) {
  const program = readMethod(assembly);
  return (...args) => replay(program, args, []);
}

function equal(left, right) {
  // Hole is a VM sentinel, neither null nor undefined. Both comparisons in
  // the fixture use Ark EQ/NOTEQ, which otherwise perform loose equality.
  return left === hole || right === hole ? left === right : left == right;
}

function observe(run, scenario) {
  const saved = {}, firstError = {}, secondError = {};
  const events = [], calls = [];
  let steps = 0, closes = 0;
  const iterator = {
    get next() { events.push('next.get'); return advance; },
    get return() {
      events.push('return.get');
      if (scenario === 'getter' || scenario === 'getter-handler-error') throw firstError;
      if (scenario === 'missing') return undefined;
      if (scenario === 'nullish') return null;
      return close;
    },
  };
  function advance() {
    assert.equal(this, iterator);
    events.push('next.call');
    return steps++ ? {done: true} : {done: false, value: 'first'};
  }
  function close() {
    assert.equal(this, iterator);
    events.push('return.call');
    const index = closes++;
    if (index === 0 && ['call', 'repeat', 'second-error', 'call-handler-error'].includes(scenario)) throw firstError;
    if (index === 0 && scenario === 'primitive') return 0;
    if (index === 1 && scenario === 'second-error') throw secondError;
    if (index === 1 && scenario === 'repeat') return {done: false, value: 'second'};
    return {done: true};
  }
  const iterable = {
    [Symbol.iterator]() { assert.equal(this, iterable); events.push('iterator.call'); return iterator; },
  };
  const errorLabel = error => error === firstError ? 'first-error' : error === secondError ? 'second-error' : error?.name;
  const args = [iterable, value => { events.push('choose:' + value); return true; },
    (value, error) => {
      events.push(`caught:${value}:${errorLabel(error)}`);
      if (scenario.endsWith('-handler-error')) throw secondError;
    }, saved];
  let result;
  try {
    const value = run(args, calls);
    assert.ok(value === saved || value === null);
    result = value === saved ? 'saved' : 'null';
  } catch (error) {
    if (error instanceof assert.AssertionError) throw error;
    result = errorLabel(error);
  }
  return {events, result, calls: calls.map(({pc, callee}) => {
    assert.ok(callee === advance || callee === close, 'Unexpected fixture callee');
    return {pc, method: callee === advance ? 'next' : 'return'};
  })};
}

export function checkReentry(assembly, native, name, level) {
  const program = readMethod(assembly);
  const internal = name !== 'plain-return' && name !== 'outer-handler';
  const originalResult = name === 'inner-break' ? 'null' : 'saved';
  const start = ['iterator.call', 'next.get', 'next.call', 'choose:first', 'return.get'];
  const scenarios = ['getter', 'call', 'primitive', 'repeat', 'second-error', 'missing', 'nullish', 'success'];
  if (internal && name !== 'nested-handlers') scenarios.push('getter-handler-error', 'call-handler-error');
  for (const scenario of scenarios) {
    const label = `${name} O${level} ${scenario}`;
    const {calls, ...bytecode} = observe((args, trace) => replay(program, args, trace), scenario);
    const {events, result} = observe(args => native(...args), scenario);
    const source = {events, result};
    if (internal) {
      const model = observe(args => explicitLoop(args, originalResult === 'saved'), scenario);
      assert.deepEqual(bytecode, {events: model.events, result: model.result}, label);
    }
    if (!internal || ['missing', 'nullish', 'success'].includes(scenario)) {
      assert.deepEqual(bytecode, source, label);
      continue;
    }
    const error = scenario === 'primitive' ? 'TypeError' : 'first-error';
    const initialCall = !scenario.startsWith('getter');
    const beforeCatch = initialCall ? [...start, 'return.call'] : start;
    assert.deepEqual(source, {events: beforeCatch, result: error}, label);
    if (scenario.endsWith('-handler-error')) {
      assert.deepEqual(bytecode, {events: [...beforeCatch, `caught:first:${error}`], result: 'second-error'}, label);
      assert.deepEqual(calls.map(call => call.method), initialCall ? ['next', 'return'] : ['next'], label);
      continue;
    }
    const retried = scenario === 'getter' ? 'next' : 'return';
    const expectedEvents = [...beforeCatch, `caught:first:${error}`, retried + '.call'];
    if (scenario === 'repeat') expectedEvents.push('choose:second');
    const expectedResult = scenario === 'repeat' ? originalResult : scenario === 'second-error' ? 'second-error' : 'null';
    assert.deepEqual(bytecode, {events: expectedEvents, result: expectedResult}, label);
    assert.deepEqual(calls.map(call => call.method), initialCall ? ['next', 'return', retried] : ['next', retried], label);
    assert.equal(calls[0].pc, calls.at(-1).pc, label);
  }
}

// Reference model for these re-entering methods with a non-throwing reporter.
// The oracle supplies its own intrinsics. Production source would have to
// preserve the receiver without depending on a mutable public apply property.
function explicitLoop([iterable, choose, report, saved], returnsSaved) {
  const iterator = iterable[Symbol.iterator]();
  let method = iterator.next, closed = false;
  while (true) {
    const step = apply(method, iterator, []);
    if (!isObject(step)) throw new TypeError();
    if (step.done) return null;
    const value = step.value;
    try {
      if (!choose(value)) continue;
      if (!closed) {
        closed = true;
        method = iterator.return;
        if (method != null && !isObject(apply(method, iterator, []))) throw new TypeError();
      }
      return returnsSaved ? saved : null;
    } catch (error) {
      report(value, error);
    }
  }
}
