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
