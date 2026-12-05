import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, compiler] = process.argv.slice(2);
const scratch = mkdtempSync(join(process.cwd(), 'abcd-short-circuit-stores-'));
const source = `
export function optional(target, state, source) {
  target?.accept((state.saved = source.read()) || source.alternate());
}
export function required(target, state, source) {
  target.accept((state.saved = source.read()) || source.alternate());
}
export function truthy(target, state, source) {
  target?.accept((state.saved = source.read()) && source.alternate());
}
export function nullish(target, state, source) {
  target.accept((state.saved = source.read()) ?? source.alternate());
}
export function computed(target, state, source) {
  target[source.member()]((state.saved = source.read()) || source.alternate());
}
export function multiple(target, state, source) {
  target.accept((state.saved = source.read()) || source.alternate(),
    (state.second = source.next()) || source.after());
}`;
const marker = {};
function observe(run, value, failure, targetKind) {
  const events = [];
  let target;
  const step = (...event) => {
    events.push(event);
    if (failure === event[0]) throw marker;
  };
  const original = function(...args) { step('call', this === target, ...args); };
  const replacement = () => { step('replacement'); };
  if (targetKind === 'absent') target = null;
  else target = {get accept() { step('getter'); return targetKind === 'noncallable' ? 1 : original; }};
  const state = {
    set saved(current) {
      step('setter', current);
      Object.defineProperty(target, 'accept', {value: replacement, configurable: true});
    },
    set second(current) { step('second setter', current); },
  };
  const source = {
    member() { step('member key'); return 'accept'; },
    read() { step('read'); return value; },
    alternate() { step('alternate'); return 'other'; },
    next() { step('next'); return value; },
    after() { step('after'); return 'after'; },
  };
  try {
    run(target, state, source);
    return {events};
  } catch (cause) {
    return {events, cause: cause === marker ? 'marker' : cause.name};
  }
}

try {
  const input = join(scratch, 'stores.js');
  writeFileSync(input, source);
  const expected = await import('data:text/javascript,' + encodeURIComponent(source));
  let comparisons = 0;
  for (const level of [0, 2]) {
    const out = join(scratch, `O${level}`);
    execFileSync(compiler, ['--extension=js', '--module', '--merge-abc', '--target-api-version=18',
      `--opt-level=${level}`, `--output=${out}.abc`, input]);
    execFileSync(engine, [`${out}.abc`, out, '--debug-artifacts', '--workers', '8']);
    const rows = JSON.parse(readFileSync(join(out, 'manifest.json'), 'utf8')).records;
    const record = rows.find(row => row.source_status !== 2);
    assert.equal(record.source_complete, true, JSON.stringify(record));
    const actual = await import(pathToFileURL(join(out, record.source)).href);
    for (const name of Object.keys(expected))
      for (const value of [undefined, null, false, -0, 1, ''])
        for (const failure of [undefined, 'member key', 'getter', 'read', 'setter', 'alternate', 'call', 'next', 'second setter', 'after'])
          for (const target of ['member', 'noncallable', 'absent']) {
            const args = [value, failure, target];
            assert.deepEqual(observe(actual[name], ...args), observe(expected[name], ...args),
              `O${level}/${name}/${String(value)}/${failure}/${target}`);
            ++comparisons;
          }
  }
  console.log(`${comparisons} short-circuit argument store behavior comparisons`);
} finally {
  rmSync(scratch, {recursive: true, force: true});
}
