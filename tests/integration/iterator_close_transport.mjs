import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, compiler] = process.argv.slice(2);
const root = mkdtempSync(join(tmpdir(), 'abcd-iterator-close-transport-'));
const variants = {
  carryItem: `export function select(values, check) {
    let result = 0, previous = 0;
    outer: for (let i = 0; i < 2; i++) {
      for (const item of values) {
        if (check(item, i)) { result = item; continue outer; }
        previous = item;
      }
    }
    return [result, previous];
  }`,
  carryPrevious: `export function select(values, check) {
    let result = 1, previous = 2;
    outer: for (let i = 0; i < 3; i++) {
      for (const item of values) {
        if (check(item, i)) {
          const saved = previous;
          const copy = saved;
          result = copy; previous = item;
          continue outer;
        }
        previous = item;
      }
    }
    return [result, previous];
  }`,
  returnNullish: `export function select(values, check) {
    for (const item of values) {
      if (check(item)) return item.value ?? '';
    }
    return '';
  }`,
  returnConditional: `export function select(values, check) {
    for (const item of values) {
      if (check(item)) return item.flag ? item.left : item.right;
    }
    return 0;
  }`,
  returnOptional: `export function select(values, check) {
    for (const item of values) {
      if (check(item)) return item.value?.field ?? '';
    }
    return '';
  }`,
  returnThroughCatch: `export function select(values, check) {
    try {
      for (const item of values) {
        if (check(item)) return item.flag ? item.left : item.right;
      }
    } catch (failure) { return failure; }
    return 0;
  }`,
};

function trace(select, length, selectAt, failAt, outcome) {
  const events = [];
  const bodyError = new RangeError('body');
  const closeError = new URIError('close');
  const right = {};
  const left = {get field() { events.push('get field'); return right; }};
  const items = Array.from({length}, (_, index) => ({
    get value() {
      events.push('get value');
      return [left, null, undefined][index];
    },
    get flag() { events.push('get flag'); return index !== 1; },
    get left() {
      events.push('get left');
      if (index === 2) throw bodyError;
      return left;
    },
    get right() { events.push('get right'); return right; },
  }));
  const values = {[Symbol.iterator]() {
    events.push('acquire');
    let at = 0;
    const iterator = {get next() {
      events.push('get next');
      return function () {
        events.push(['next', this === iterator, at]);
        return at < items.length ? {done: false, value: items[at++]} : {done: true};
      };
    }};
    if (outcome !== 'missing') Object.defineProperty(iterator, 'return', {get() {
      events.push('get return');
      if (outcome === 'getter throws') throw closeError;
      if (outcome === 'null') return null;
      return function () {
        events.push(['return', this === iterator]);
        if (outcome === 'call throws') throw closeError;
        return outcome === 'primitive' ? 1 : {};
      };
    }});
    return iterator;
  }};
  const identify = value => {
    if (items.includes(value)) return items.indexOf(value) + 10;
    if (value === left) return ['object', 'left'];
    if (value === right) return ['object', 'right'];
    if (value === bodyError) return ['error', 'body'];
    if (value === closeError) return ['error', 'close'];
    if (value instanceof Error) return ['error', value.name];
    return value;
  };
  try {
    let calls = 0;
    const result = select(values, (item, iteration) => {
      events.push(['check', identify(item), iteration]);
      if (++calls === failAt) throw bodyError;
      return selectAt === identify(item) - 10;
    });
    events.push(['result', Array.isArray(result) ? result.map(identify) : identify(result)]);
  } catch (error) {
    events.push(['throw', error.name, error === bodyError, error === closeError]);
  }
  return events;
}

try {
  let cases = 0;
  for (const [name, source] of Object.entries(variants)) {
    const expected = (await import('data:text/javascript,' + encodeURIComponent(source))).select;
    const input = join(root, name + '.js');
    writeFileSync(input, source);
    for (const optimization of [0, 2]) {
      const output = join(root, `${name}-O${optimization}`);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--target-api-version=12',
        `--opt-level=${optimization}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--value-source']);
      const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = manifest.records.find(item => item.source_status !== 2);
      assert.ok(record?.source_complete, `${name}/O${optimization} ${JSON.stringify(record?.source_failure)}`);
      const actual = (await import(pathToFileURL(join(output, record.source)))).select;
      for (const length of [0, 1, 3])
        for (const at of [-1, 0, 1, 2])
          for (const fail of [0, 1, 2, 3])
            for (const outcome of ['object', 'missing', 'null', 'primitive', 'getter throws', 'call throws']) {
              assert.deepEqual(trace(actual, length, at, fail, outcome), trace(expected, length, at, fail, outcome),
                `${name}/O${optimization}/${length}/${at}/${fail}/${outcome}`);
              cases++;
            }
    }
  }
  console.log(JSON.stringify({cases}));
} finally {
  rmSync(root, {recursive: true, force: true});
}
