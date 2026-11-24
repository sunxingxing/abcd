import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [structure, compiler] = process.argv.slice(2);
const root = mkdtempSync(join(tmpdir(), 'abcd-iterator-lexical-exits-'));
const iteration = 'total += visit(item);';
const loop = `for (const item of items) { ${iteration} }`;
const exits = `outer: {
  middle: {
    inner: {
      try {
        total = visit(total);
        if (mode === 0) break outer;
        if (mode === 1) break middle;
        if (mode === 2) break inner;
        total = visit(10);
      } catch (error) {
        total = visit(error);
      }
      total += visit(20);
    }
    total += visit(30);
  }
  total += visit(40);
}`;
const bodies = {
  after: `${loop} ${exits}`,
  before: `${exits} ${loop}`,
  within: `for (const item of items) { ${iteration} ${exits} }`,
  enclosed: `try { ${loop} ${exits} } catch (error) { total += visit(error); }`,
};
const awaitedExits = exits.replace('visit(total)', 'await wait(total)');
const asyncLoop = `for await (const item of items) { ${iteration} }`;
const cases = [
  ...Object.entries(bodies).map(([name, body]) => ({name, body})),
  {name: 'suspended', body: `${loop} ${awaitedExits}`, suspended: true},
  {name: 'async-iterator', body: `${asyncLoop} ${awaitedExits}`, suspended: true, asyncLoop: true},
  {name: 'async-enclosed', body: `try { ${asyncLoop} ${awaitedExits} } catch (error) { total += visit(error); }`,
    suspended: true, asyncLoop: true},
  {name: 'return-after-await',
    body: 'for (const item of items) { if (await wait(item) === mode) return; total += visit(item); }',
    suspended: true},
  {name: 'return-through-catch',
    body: `try {
      for (const item of items) { if (await wait(item) === mode) return; total += visit(item); }
    } catch (error) { total += visit(error); }`,
    suspended: true},
];

async function observe(run, length, mode, failure, closeThrows, asyncIterator) {
  const events = [];
  const marker = new Error('original');
  const closeError = new Error('close');
  const step = event => {
    events.push(event);
    if (event === failure) throw marker;
  };
  const items = {[asyncIterator ? Symbol.asyncIterator : Symbol.iterator]() {
    step('acquire');
    let index = 0;
    const iterator = {
      get next() {
        step('get next');
        return function () {
          assert.equal(this, iterator);
          try {
            step(`next ${index}`);
            const result = index < length ? {value: ++index, done: false} : {done: true};
            return asyncIterator ? Promise.resolve(result) : result;
          } catch (error) {
            if (asyncIterator) return Promise.reject(error);
            throw error;
          }
        };
      },
      return() {
        assert.equal(this, iterator);
        step('close');
        if (asyncIterator) return closeThrows ? Promise.reject(closeError) : Promise.resolve({});
        if (closeThrows) throw closeError;
        return {};
      },
    };
    return iterator;
  }};
  try {
    const result = await run(items, mode, value => {
      step(value === marker ? 'caught' : `visit ${value}`);
      return value === marker ? 91 : value * 2;
    }, async value => {
      step('await');
      return value * 2;
    });
    return {events, result};
  } catch (error) {
    if (error !== marker && error !== closeError) throw error;
    return {events, thrown: error.message};
  }
}

try {
  for (const {name, body, suspended, asyncLoop} of cases) {
    const input = join(root, `${name}.js`);
    const code = `export ${suspended ? 'async ' : ''}function run(items, mode, visit, wait) {
      let total = 0; ${body} return total;
    }`;
    writeFileSync(input, code);
    const {run: original} = await import('data:text/javascript,' + encodeURIComponent(code));
    for (const level of [0, 2]) {
      const label = `${name}-O${level}`;
      const output = join(root, label);
      const abc = `${output}.abc`;
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js',
        '--target-api-version=18', `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(structure, [abc, output, '--value-source']);
      const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = manifest.records.find(entry => entry.source_status !== 2);
      assert.ok(record?.source_complete, `${label} ${JSON.stringify(record?.source_failure)}`);
      const {run} = await import(pathToFileURL(join(output, record.source)));
      const failures = [undefined, 'acquire', 'get next', 'next 1', 'visit 0', 'visit 1',
        'visit 10', 'visit 20', 'visit 30', 'visit 40'];
      if (suspended) failures.push('await');
      for (const asyncIterator of asyncLoop ? [false, true] : [false])
        for (const length of [0, 1, 3]) for (const mode of [0, 1, 2, 3])
          for (const failure of failures) for (const closeThrows of [false, true])
            assert.deepEqual(await observe(run, length, mode, failure, closeThrows, asyncIterator),
              await observe(original, length, mode, failure, closeThrows, asyncIterator),
              `${label} ${length} ${mode} ${failure} ${closeThrows} ${asyncIterator}`);
    }
  }
} finally {
  rmSync(root, {recursive: true, force: true});
}
