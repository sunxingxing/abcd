import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';

const [engine, compiler] = process.argv.slice(2);
const scratch = mkdtempSync(join(tmpdir(), 'abcd-retained-call-selection-'));
const cases = [null, undefined, 'object'];
const failureSites = [undefined, 'length', 'pop getter', 'pop', 'debug getter', 'field', 'coercion', 'debug'];

function observe(run, item, failure) {
  const trace = [];
  const raised = new Error('sentinel');
  const sender = {};
  const step = name => {
    trace.push(name);
    if (failure === name) throw raised;
  };
  const object = {get objectId() {
    step('field');
    return {[Symbol.toPrimitive]() { step('coercion'); return 42; }};
  }};
  const items = [object, item === 'object' ? object : item];
  const list = {
    get length() { step('length'); return items.length; },
    get pop() {
      step('pop getter');
      return function () {
        assert.equal(this, list);
        step('pop');
        return items.pop();
      };
    },
  };
  const log = {get debug() {
    step('debug getter');
    return function (tag, receiver, text) {
      assert.equal(this, log);
      assert.equal(tag, 'tag');
      assert.equal(receiver, sender);
      trace.push(text);
      step('debug');
    };
  }};
  const result = run(log, 'tag', sender, list);
  if (!Array.isArray(result)) return {trace, result};
  assert.equal(result[1], sender);
  assert.equal(result[2], raised);
  return {trace, caughtAt: result[0]};
}

// Substitute an already initialized binding in Node. The compiled input
// still exercises both the eager and lazy module read/guard pairs.
function load(source) {
  const portableSource = source.replace(/^import (?:lazy )?\{\s*log\s*\} from ["']dep["'];\s*$/m,
    'let log; export function setLog(value) { log = value; }');
  assert.notEqual(portableSource, source);
  return import(`data:text/javascript,${encodeURIComponent(portableSource)}`);
}

let compared = 0;
try {
  for (const loading of ['', 'lazy ']) {
    const source = `import ${loading}{ log } from "dep";
export function run(tag, sender, list) {
  let state = 0;
  try {
    while (list.length) {
      state++;
      const item = list.pop();
      log.debug(tag, sender, 'prefix' + item?.objectId + '');
    }
  } catch (error) {
    return [state, sender, error];
  }
  return state;
}
`;
    const input = join(scratch, 'retained.js');
    writeFileSync(input, source);
    const oracle = await load(source);
    for (const api of [12, 18]) for (const level of [0, 2]) {
      const label = `${loading || 'eager'}API${api}-O${level}`;
      const out = join(scratch, `${loading.trim() || 'eager'}-${api}-${level}`);
      const profile = api === 12 ? ['--target-api-sub-version=beta3'] : [];
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js',
        `--target-api-version=${api}`, ...profile, `--opt-level=${level}`, `--output=${out}.abc`, input]);
      execFileSync(engine, [`${out}.abc`, out, '--value-source']);
      const manifest = JSON.parse(readFileSync(join(out, 'manifest.json'), 'utf8'));
      const [record] = manifest.records.filter(row => row.source_status !== 2);
      assert.equal(record.source_complete, true, `${label}: ${JSON.stringify(record.source_failure)}`);
      const recovered = await load(readFileSync(join(out, record.source), 'utf8'));
      const bind = module => (log, ...args) => { module.setLog(log); return module.run(...args); };
      for (const item of cases) for (const failure of failureSites) {
        assert.deepEqual(observe(bind(recovered), item, failure), observe(bind(oracle), item, failure),
          `${label}, ${item}, ${failure}`);
        compared++;
      }
    }
  }
} finally {
  rmSync(scratch, {recursive: true, force: true});
}
console.log(`${compared} comparisons of retained call operands, receivers and catch state`);
