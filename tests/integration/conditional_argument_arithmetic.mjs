import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, compiler] = process.argv.slice(2);
const base = 'left() * right() + state.model?.size';
const composed = base + ' * (defaults.amount ?? 0)';
const optionalSum = '(state.model?.label ?? "") + state.model?.size';
const variants = {
  twoInArm: `receiver.resize(flag.selected ? ${base} : ${composed})`,
  threeInArm: `receiver.resize(flag.selected ? ${base} : ${composed} / (defaults.scale ?? 1))`,
  twoInArmAndSuffix: `receiver.resize((flag.selected ? ${base} : ${composed}) * (defaults.scale ?? 1))`,
  oneInEachArmAndSuffix: `receiver.resize((flag.selected ? ${base} : ${base}) * (defaults.scale ?? 1))`,
  returnWithoutMember: `flag.selected ? ${base} : ${composed}`,
  memberWithoutOuterSelection: `receiver.resize(${composed})`,
  testedAndKeptWithSibling: `receiver.resize({ value: flag.selected ? ${optionalSum} : state.model?.size })`,
  testedAndKeptInBothArms: `receiver.resize({ value: flag.selected ? ${optionalSum} : (${optionalSum}) * defaults.scale })`,
};
const selectedArguments = {
  siblings: 'receiver.resize(new Size(left?.size, right?.size))',
  four: 'receiver.resize(new Size(left?.size, right?.size, data?.size, last?.size))',
  ordered: 'receiver.resize(new Size(data.before, flag.selected ? left : undefined, right?.size, data.after))',
  computed: 'receiver[data.key](new Size(left?.map(() => data.value), right?.size).value)',
  arithmetic: 'receiver.resize(new Size(left?.size, right?.size).value + data.after)',
  awaited: 'await receiver.resize(new Size(left?.size, right?.size))',
  finalized: 'receiver.resize(new Size(left?.size, right?.size))',
};

async function observeTransports(run, absent, selected, fault) {
  const marker = {};
  const token = {};
  const events = [];
  const at = (site, value) => {
    events.push(site);
    if (site === fault) throw marker;
    return value;
  };
  const receiver = {
    get resize() {
      return at('read member', function (argument) {
        assert.equal(this, receiver);
        return at('member call', argument);
      });
    },
  };
  function Size(...values) {
    assert.equal(new.target, Size);
    at('constructor', undefined);
    events.push(values.map(value => value === token ? 'token' :
      value && typeof value === 'object' ? 'object' : value));
    Object.defineProperty(this, 'value', {get() { return at('read result', 3); }});
  }
  const left = {
    get size() { return at('left', token); },
    get map() {
      return at('read map', function (callback) {
        assert.equal(this, left);
        at('map call');
        return callback();
      });
    },
  };
  const right = {get size() {
    Object.defineProperty(receiver, 'resize', {value() { assert.fail('callee was read again'); }});
    return at('right', 2);
  }};
  const data = {
    get key() { return at('key', 'resize'); },
    get size() { return at('data', 5); },
    get before() { return at('before', token); },
    get after() { return at('after', 7); },
    get value() { return at('closure', token); },
  };
  const last = {get size() { return at('last', 11); }};
  const flag = {get selected() { return at('predicate', selected); }};
  try {
    const result = await run(receiver, Size, data, absent === 'left' ? undefined : left,
      absent === 'right' ? null : right, last, flag, () => at('finally'));
    return { events, result: result === marker ? 'caught marker' : result && typeof result === 'object' ? 'instance' : result };
  } catch (error) {
    assert.equal(error, marker);
    return { events, result: 'escaped marker' };
  }
}

function observe(resize, selected, size, amount, scale, fault) {
  const events = [];
  const exception = new Error('sentinel');
  const at = (site, result) => {
    events.push(site);
    if (site === fault) throw exception;
    return result;
  };
  const receiver = {};
  Object.defineProperty(receiver, 'resize', {
    configurable: true,
    get() {
      return at('member', function (argument) {
        assert.equal(this, receiver);
        return at('invoke', argument);
      });
    },
  });
  const flag = {get selected() { return at('selected', selected); }};
  const model = {
    get size() { return at('size', size); },
    get label() {
      Object.defineProperty(receiver, 'resize', {
        get: () => assert.fail('the argument replaced the member before it was read'),
      });
      return at('label', size === null ? null : {
        [Symbol.toPrimitive]() { return at('coerce-label', String(size)); },
      });
    },
  };
  const state = {get model() { return at('model', size === undefined ? undefined : model); }};
  const defaults = {
    get amount() { return at('amount', amount); },
    get scale() { return at('scale', scale); },
  };
  const left = () => {
    Object.defineProperty(receiver, 'resize', {
      get: () => assert.fail('the argument replaced the member before it was read'),
    });
    return at('left', {[Symbol.toPrimitive]() { return at('coerce-left', 2); }});
  };
  const right = () => at('right', {[Symbol.toPrimitive]() { return at('coerce-right', 4); }});
  try {
    return {events, result: resize(receiver, flag, state, defaults, left, right)};
  } catch (error) {
    assert.equal(error, exception);
    return {events, threw: true};
  }
}

const root = mkdtempSync(join(tmpdir(), 'abcd-conditional-argument-'));
try {
  let checked = 0;
  for (const [name, expression] of Object.entries(selectedArguments)) {
    const fixture = `export ${name === 'awaited' ? 'async ' : ''}function resize(receiver, Size, data, left, right, last, flag, finish) {
      try { return ${expression}; } catch (error) { return error; }
      ${name === 'finalized' ? 'finally { finish(); }' : ''}
    }`;
    const expected = (await import('data:text/javascript,' + encodeURIComponent(fixture))).resize;
    const input = join(root, name + '.js');
    writeFileSync(input, fixture);
    for (const api of [12, 18]) for (const opt of [0, 2]) {
      const output = join(root, `${name}-API${api}-O${opt}`);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', `--target-api-version=${api}`,
        `--opt-level=${opt}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--value-source']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json')));
      const record = records.find(row => row.source_status !== 2);
      const label = `${name}/API${api}/O${opt}`;
      assert.ok(record?.source_complete, `${label} ${JSON.stringify(record?.source_failure)}`);
      const actual = (await import(pathToFileURL(join(output, record.source)))).resize;
      for (const absent of [null, 'left', 'right']) for (const selected of [true, false]) {
        for (const fault of [null, 'read member', 'key', 'before', 'left', 'read map', 'map call',
          'closure', 'predicate', 'right', 'data', 'last', 'after', 'constructor', 'read result', 'member call', 'finally']) {
          const observed = await observeTransports(actual, absent, selected, fault);
          const reference = await observeTransports(expected, absent, selected, fault);
          // The pinned Ark frontend protects its copied finalizer on both
          // returns. A throwing finalizer also reaches the catch return and
          // the exceptional finalizer, as observed on API12/18 O0/O2 ABC.
          if (name === 'finalized' && fault === 'finally') reference.events.push('finally', 'finally');
          assert.deepEqual(observed, reference, `${label}/${absent}/${selected}/${fault}`);
          ++checked;
        }
      }
    }
  }
  const faults = [null, 'member', 'selected', 'left', 'right', 'coerce-left', 'coerce-right',
    'model', 'label', 'coerce-label', 'size', 'amount', 'scale', 'invoke'];
  for (const [name, expression] of Object.entries(variants)) {
    const fixture = `export function resize(receiver, flag, state, defaults, left, right) {
      return ${expression};
    }`;
    const expected = (await import('data:text/javascript,' + encodeURIComponent(fixture))).resize;
    const input = join(root, name + '.js');
    writeFileSync(input, fixture);
    for (const opt of [0, 2]) {
      const output = join(root, `${name}-O${opt}`);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=ts', '--target-api-version=18',
        `--opt-level=${opt}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--value-source']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      assert.ok(record?.source_complete, `${name}/O${opt} ${JSON.stringify(record?.source_failure)}`);
      const actual = (await import(pathToFileURL(join(output, record.source)))).resize;
      for (const selected of [true, false]) for (const size of [undefined, null, 0, 2]) {
        for (const amount of [undefined, -0, 3]) for (const scale of [undefined, -0, 5]) {
          for (const fault of faults) {
            assert.deepEqual(observe(actual, selected, size, amount, scale, fault),
              observe(expected, selected, size, amount, scale, fault), `${name}/O${opt}/${fault}`);
            ++checked;
          }
        }
      }
    }
  }
  console.log(JSON.stringify({checked}));
} finally {
  rmSync(root, {recursive: true, force: true});
}
