import assert from 'node:assert/strict';
import {execFileSync, spawnSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import vm from 'node:vm';

const poison = {poison: true};
function load(option) {
  const source = execFileSync(process.argv[2], [option], {encoding: 'utf8'});
  assert.ok(source.includes('new ') && source.includes('constructor('));
  assert.ok(!source.includes('...') && !source.includes('Reflect.') && !source.includes('.apply('));
  const context = vm.createContext({poison});
  vm.runInContext(`
    for (const key of ['0', '1']) Object.defineProperty(Array.prototype, key, {
      get() { throw poison; }, set() { throw poison; }, configurable: true
    });
    Array.prototype[Symbol.iterator] = function() { throw poison; };
    Reflect.construct = function() { throw poison; };
    Array = function() { throw poison; };
  `, context);
  return vm.runInContext(source, context);
}
const early = load('--computed-source'), late = load('--late-source');
const caught = load('--caught-source'), lateCaught = load('--late-caught-source');
const empty = load('--empty-source'), buffer = load('--buffer-source');
const payloads = [undefined, null, false, true, 0, -0, 1, NaN, Infinity, '', 'text',
  0n, 1n, Symbol('identity'), {}, [], () => {}];
const reflectConstruct = Reflect.construct;
// The constructor is recovered from actual class-creation bytecode and a
// prepared constructor body returning its first parameter. This oracle copies
// the pinned array indices, independent of recovered syntax or an iterator.
function reference(provider, input, isLate, catches) {
  const Known = class Known {constructor(first, second) {return first;}};
  const run = () => {
    if (!isLate) provider.ctor;
    const args = [];
    for (let a = 0; a < 2; ++a) Object.defineProperty(args, String(a), {
      value: input.value, writable: true, enumerable: true, configurable: true,
    });
    if (isLate) provider.ctor;
    const length = args.length, copied = [];
    for (let a = 0; a < length; ++a) copied[a] = args[a];
    return reflectConstruct(Known, copied, Known);
  };
  if (!catches) return run();
  try {return run();} catch (error) {return error;}
}
function scenario(fn, first, second, fail, isLate, catches) {
  const trace = []; let reads = 0;
  // This getter returns a deliberately unsafe unknown constructor value. The
  // bytecode observes it but constructs its separately created class identity.
  const unknown = new Proxy(() => {}, {get() {assert.fail('unknown value used as target');}});
  const provider = {get ctor() {trace.push(['ctor']); if (fail === 1) throw first; return unknown;}};
  const input = {get value() {
    trace.push(['value', reads]);
    if (fail === reads + 2) throw first;
    return reads++ === 0 ? first : second;
  }};
  let result, threw = false;
  try {result = fn(provider, input);} catch (error) {threw = true; result = error;}
  if (fail) {
    assert.equal(threw, !catches); assert.ok(Object.is(result, first));
  } else {
    assert.equal(threw, false);
    if (first !== null && (typeof first === 'object' || typeof first === 'function')) assert.equal(result, first);
    else {
      assert.equal(Object.getPrototypeOf(result).constructor.name, 'Known');
      assert.equal(Object.getPrototypeOf(result).constructor.length, 2);
      assert.deepEqual(Reflect.ownKeys(result), []);
    }
  }
  return trace;
}
let cases = 0;
for (const first of payloads) for (const second of payloads) for (const fail of [0, 1, 2, 3])
  for (const [fn, isLate, catches] of [[early, false, false], [late, true, false], [caught, false, true], [lateCaught, true, true]]) {
    const expected = scenario((provider, input) => reference(provider, input, isLate, catches), first, second, fail, isLate, catches);
    const actual = scenario(fn, first, second, fail, isLate, catches);
    assert.deepEqual(actual, expected); ++cases;
  }
for (const fn of [empty, buffer]) {
  const first = fn(), second = fn(); assert.notEqual(first, second);
  assert.equal(Object.getPrototypeOf(first).constructor.name, 'Known');
  assert.notEqual(Object.getPrototypeOf(first), Object.getPrototypeOf(second)); ++cases;
}
for (const option of ['--unknown-refusal', '--unknown-getter-refusal'])
  assert.equal(execFileSync(process.argv[2], [option], {encoding: 'utf8'}), '');
// Boundary model grounded in v7 NewObject -> Proxy::ConstructInternal: a proxy
// of an arrow with a construct trap can observe a trap lookup on that route.
// Native new checks IsConstructor first. This is not an Ark VM execution test.
const arrow = () => {}, token = {}, trace = [];
const handler = {get construct() {trace.push('trap'); return () => token;}};
const proxy = new Proxy(arrow, handler);
assert.throws(() => reflectConstruct(proxy, []), TypeError); assert.deepEqual(trace, []);
assert.equal(handler.construct(arrow, [], proxy), token); assert.deepEqual(trace, ['trap']);

for (const [late, catches] of [[false, false], [false, true], [true, false], [true, true]]) {
  const option = `--hosted-${late ? 'late-' : ''}${catches ? 'caught-' : ''}source`;
  const source = execFileSync(process.argv[2], [option], {encoding: 'utf8'});
  const log = [];
  const failure = {};
  const value = {};
  const handler = {
    get construct() {
      log.push('trap');
      return (target, args, newTarget) => {
        assert.equal(target, arrow);
        assert.equal(newTarget, nonConstructibleProxy);
        assert.equal(args.length, 2);
        assert.equal(args[0], value);
        assert.equal(args[1], value);
        return token;
      };
    },
  };
  const nonConstructibleProxy = new Proxy(arrow, handler);
  // Only this test controls the target and its handler. The production binding
  // must be a VM primitive because ordinary JS cannot inspect arbitrary proxies.
  function arkConstructApply(target, args) {
    log.push('host');
    const copy = [];
    for (let i = 0, length = args.length; i < length; ++i) copy[i] = args[i];
    if (target === nonConstructibleProxy) return handler.construct(arrow, copy, target);
    return reflectConstruct(target, copy, target);
  }
  const context = vm.createContext({arkConstructApply, poison});
  vm.runInContext('Array.prototype[Symbol.iterator] = function() { throw poison; };', context);
  const recover = vm.runInContext(source, context);
  let target = nonConstructibleProxy;
  let fail = false;
  const provider = {get ctor() {log.push('ctor'); return target;}};
  const input = {get value() {log.push('value'); if (fail) throw failure; return value;}};
  const inputs = late ? ['value', 'value', 'ctor'] : ['ctor', 'value', 'value'];
  assert.equal(recover(provider, input), token);
  assert.deepEqual(log.splice(0), [...inputs, 'host', 'trap']);
  target = class Target {constructor(first, second) {this.args = [first, second]; this.target = new.target;}};
  const instance = recover(provider, input);
  assert.deepEqual(instance.args, [value, value]);
  assert.equal(instance.target, target);
  assert.deepEqual(log.splice(0), [...inputs, 'host']);
  target = class Throwing {constructor() {throw failure;}};
  if (catches) assert.equal(recover(provider, input), failure);
  else assert.throws(() => recover(provider, input), error => error === failure);
  assert.deepEqual(log.splice(0), [...inputs, 'host']);
  fail = true;
  if (catches) assert.equal(recover(provider, input), failure);
  else assert.throws(() => recover(provider, input), error => error === failure);
  assert.deepEqual(log, late ? ['value'] : ['ctor', 'value']);
  cases += 4;
}
console.log(`${cases} native and hosted apply cases passed`);

const [structure, fixtures] = process.argv.slice(3);
if (structure && fixtures) {
  const dir = mkdtempSync(join(tmpdir(), 'abcd-construct-host-'));
  try {
    for (const mode of ['O0', 'default']) {
      const abc = join(fixtures, `refusal-${mode}.abc`);
      const portable = join(dir, `portable-${mode}`);
      execFileSync(structure, [abc, portable, '--value-source']);
      const refused = JSON.parse(readFileSync(join(portable, 'manifest.json'), 'utf8'))
          .records.find(record => record.source_status !== 2);
      assert.equal(refused.source_status, 3);
      assert.ok(refused.source_failure.causes.some(cause => cause.domain === 'abcd::source::CallPlanError' && cause.value === 9));
      const hosted = join(dir, `hosted-${mode}`);
      execFileSync(structure, [abc, hosted, '--value-source', '--host-construct-apply', 'arkConstructApply']);
      const record = JSON.parse(readFileSync(join(hosted, 'manifest.json'), 'utf8'))
          .records.find(record => record.source_status !== 2);
      assert.equal(record.source_status, 0);
      assert.deepEqual(record.host_operations, {construct_apply: 'arkConstructApply'});
      const path = join(hosted, record.source);
      const source = readFileSync(path, 'utf8');
      assert.match(source, /\(0, arkConstructApply\)\(/);
      assert.match(source, /export \{ unknown as unknown \}/);
      execFileSync(process.execPath, ['--check', path]);
    }
    for (const options of [
      ['--value-source', '--host-construct-apply', 'eval'],
      ['--value-source', '--host-construct-apply', 'not a name'],
      ['--host-construct-apply', 'arkConstructApply'],
    ]) {
      const invalid = spawnSync(structure, [join(dir, 'absent.abc'), join(dir, 'invalid'), ...options], {encoding: 'utf8'});
      assert.notEqual(invalid.status, 0);
      assert.match(invalid.stderr, /usage: abc_structure/);
    }
  } finally {
    rmSync(dir, {recursive: true, force: true});
  }
}
