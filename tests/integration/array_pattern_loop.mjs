import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, compiler] = process.argv.slice(2);
const parameters = 'input, extra, bound, start, report, advance, setup, choose';
const unpack = 'let [head, tail] = input;';
const condition = 'i < bound.count && tail !== 9999';
const loop = `for (let i = start(); ${condition}; i = advance(i)) tail = report(head, tail, i);`;
const finish = 'return [head, tail];';
const moduleSource = body => `export function run(${parameters}) { ${body} }`;
const fixtures = {
  straight: moduleSource(unpack + finish),
  for: moduleSource(unpack + loop + finish),
  while: moduleSource(unpack + `let i = start();
    while (${condition}) { tail = report(head, tail, i); i = advance(i); }` + finish),
  closure: `export function make(${parameters}) { return () => {
    ${unpack}${loop}return [head, tail, () => head];
  }; } export function run(${parameters}) { return make(${parameters})(); }`,
  async: `export async function run(${parameters}) { await setup(); ${unpack}${loop}${finish} }`,
  'two-patterns': moduleSource(unpack + 'const [other, ...rest] = extra;' + loop +
    'return [head, tail, other, rest];'),
  'test-prefix': moduleSource(`let i = start(), head, tail; while (true) {
    [head, tail] = input; if (!(i < bound.count)) break;
    report(head, tail, i); i = advance(i);
  } ${finish}`),
  'body-tail': moduleSource(`let i = start(); while (i < bound.count) {
    report(i); ${unpack} i = advance(i, head, tail);
  } return i;`),
  protected: moduleSource(`try { ${unpack}${loop}${finish} } catch (error) { return error; }`),
  'nullish-declare': moduleSource(`const target = choose();
    if (target !== null && target !== undefined) { ${unpack} target(head, tail); }`),
  'nullish-write': moduleSource(`const target = choose(); let head, tail;
    if (target !== null && target !== undefined) { [head, tail] = input; target(head, tail); }`),
  'nullish-scalar': moduleSource(`const target = choose();
    if (target !== null && target !== undefined) target(start());`),
};

async function observe(run, iterations, length, fault, close) {
  const events = [];
  const failure = {}, closeFailure = {};
  const note = (name, ...args) => {
    events.push([name, ...args]);
    if (events.length === fault) throw failure;
  };
  const iterable = name => ({[Symbol.iterator]() {
    note('iterator:' + name);
    let position = 0;
    const iterator = {
      get next() {
        note('get:next');
        return function () {
          const index = position++;
          note('next', this === iterator, index);
          return {get done() { note('done', index); return index >= length; },
            get value() { note('value', index); return index + 1; }};
        };
      },
      get return() {
        note('get:return');
        if (close === 'getter') throw closeFailure;
        if (close === 'null') return null;
        return function () {
          note('return', this === iterator);
          if (close === 'call') throw closeFailure;
          return close === 'primitive' ? 0 : {};
        };
      },
    };
    return iterator;
  }});
  const classify = value => value === failure ? 'failure' : value === closeFailure ? 'close failure' :
    value instanceof Error ? value.name : value;
  try {
    let value = await run(iterable('input'), iterable('extra'), {get count() { note('test'); return iterations; }},
      () => { note('start'); return 0; }, (...args) => { note('report', ...args); return args[1]; },
      (index, ...rest) => { note('advance', index, ...rest); return index + 1; },
      async () => { note('setup'); await Promise.resolve(); note('resume'); },
      () => { note('choose'); return [null, undefined, (...args) => note('call', ...args)][iterations]; });
    if (Array.isArray(value)) value = value.map(item => typeof item === 'function' ? item() : item);
    return {events, value: classify(value)};
  } catch (error) {
    return {events, error: classify(error)};
  }
}

const directory = mkdtempSync(join(tmpdir(), 'abcd-array-pattern-loop-'));
try {
  let comparisons = 0;
  let rejected = 0;
  for (const [name, source] of Object.entries(fixtures)) {
    const input = join(directory, name + '.js');
    writeFileSync(input, source);
    const expected = (await import('data:text/javascript;base64,' + Buffer.from(source).toString('base64'))).run;
    for (const api of [18, 24]) for (const level of [0, 2]) {
      const output = join(directory, `${name}-API${api}-O${level}`);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js',
        `--target-api-version=${api}`, `--opt-level=${level}`, `--output=${output}.abc`, input]);
      execFileSync(engine, [output + '.abc', output, '--workers', '8', '--debug-artifacts']);
      const [record] = JSON.parse(readFileSync(join(output, 'manifest.json'))).records.filter(row => row.source_status !== 2);
      if (name === 'closure' && level === 0) {
        // The unoptimized closure still lacks an independently verified
        // close continuation. The print surface must not admit it.
        assert.equal(record?.source_status, 3);
        assert.deepEqual(record.source_failure?.causes.at(-1),
          {domain: 'abcd::source::CloseEntryError', value: 2});
        ++rejected;
        continue;
      }
      assert.equal(record?.source_complete, true, `${name}/${api}/${level} ${JSON.stringify(record?.source_failure)}`);
      if (name === 'nullish-scalar') assert.match(readFileSync(join(output, record.source), 'utf8'), /\?\.\(/);
      const actual = (await import(pathToFileURL(join(output, record.source)))).run;
      for (const iterations of [0, 1, 2]) for (const length of [0, 1, 3])
        for (const close of ['plain', 'null', 'getter', 'call', 'primitive']) {
          const trace = await observe(expected, iterations, length, undefined, close);
          for (let fault = 0; fault <= trace.events.length; ++fault) {
            assert.deepEqual(await observe(actual, iterations, length, fault, close),
              await observe(expected, iterations, length, fault, close),
              `${name}/${api}/${level}/${iterations}/${length}/${fault}/${close}`);
            ++comparisons;
          }
        }
    }
  }
  const importBody = async body => (await import('data:text/javascript;base64,' +
    Buffer.from(moduleSource(body)).toString('base64'))).run;
  const beforeTest = await importBody(unpack + loop + finish);
  const afterTest = await importBody(`let head, tail;
    for (let i = start(); i < bound.count; i = advance(i)) {
      [head, tail] = input; tail = report(head, tail, i);
    } ${finish}`);
  assert.notDeepEqual(await observe(beforeTest, 0, 3, 0, 'plain'), await observe(afterTest, 0, 3, 0, 'plain'));
  console.log(JSON.stringify({comparisons, rejected, detectedMutations: 1}));
} finally {
  rmSync(directory, {recursive: true, force: true});
}
