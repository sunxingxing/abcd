// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {fileURLToPath} from 'node:url';

const [engine, compiler, ports] = process.argv.slice(2);
// After either inner break, normal control advances the outer iterator.
const source = `
export function breakAtMatch(groups, values, visit) {
  for (const group of groups)
    for (const item of values(group)) if (visit(item)) break;
  return 4;
}
export function breakAfterReport(groups, values, visit) {
  for (const group of groups) {
    for (const item of values(group)) {
      if (!visit(item)) continue;
      visit(group, item);
      break;
    }
  }
  return 4;
}`;

// A failure in the inner loop can reach a local handler without closing
// the outer iterator. Rethrowing must still execute the outer close.
const localHandlers = `
export async function localAwait(groups, values, visit) {
  for (const group of groups) {
    try {
      const items = await values(group);
      for (const item of items) visit(item);
    } catch (error) {}
  }
}
export async function localBreak(groups, values, visit) {
  for (const group of groups) {
    try {
      for (const item of values(group)) if (visit(item)) break;
    } catch (error) {}
  }
}
export async function localRethrow(groups, values, visit) {
  for (const group of groups) {
    try {
      for (const item of values(group)) visit(item);
    } catch (error) { throw error; }
  }
}`;

// A preceding ordinary try has two continuations unrelated to either close.
// Both native iterator scopes still need each other's original close ports.
const ordinaryTry = `
  for (let i = 0; i < 2; ++i) {
    try {
      if (visit(i)) continue;
      if (visit(i + 1)) break;
    } catch (error) { visit(error); }
    visit(i, -1);
  }
`;
const siblingSource = `
export function nestedSiblingBefore(groups, values, visit) {
  ${ordinaryTry}
  for (const group of groups)
    for (const item of values(group)) if (visit(group, item)) continue;
}
export function nestedOuterBreakSibling(groups, values, visit) {
  ${ordinaryTry}
  outer: for (const group of groups)
    for (const item of values(group)) if (visit(group, item)) break outer;
}`;

const linkedSource = `
export function linkedReentry(items, values, visit) {
  ${ordinaryTry}
  for (const head of items) {
    let current = head;
    while (current) {
      current.trace();
      if (visit(current)) return true;
      current = current.next;
    }
  }
  return false;
}`;

// The first multi-exit try is independent of the later close. A captured
// per-iteration decision requires the original return or break to survive
// scope cleanup. A throw-only loop has no such transfer to compose.
const singleSource = `
const wanted = true;
export async function singleReturnSibling(groups, values, visit) {
  ${ordinaryTry}
  for (const group of groups) {
    if (!await visit(group)) continue;
    let selected = false;
    await Promise.resolve(visit(group)).then(value => { selected = value === wanted; });
    if (selected) return group;
    visit(group);
  }
  return null;
}
export function singleBreakSibling(groups, values, visit) {
  ${ordinaryTry}
  for (const group of groups) {
    if (!visit(group)) continue;
    let selected = false;
    const set = value => { selected = value === wanted; };
    set(visit(group));
    if (selected) break;
    visit(group);
  }
  return null;
}
export function singleThrowSibling(groups, values, visit) {
  ${ordinaryTry}
  for (const group of groups) if (visit(group)) throw group;
}`;

// IteratorClose finishes before the pure condition in the copied finally
// body. The test and its operand both belong to the ordinary continuation.
const retainedFinally = (name, async, condition) => {
  const awaited = async ? 'await ' : '';
  return `
export ${async ? 'async ' : ''}function ${name}(items, actions) {
  const batch = ${awaited}actions.begin();
  try {
    for (const item of items) {
      if (actions.test(item)) return;
      ${awaited}actions.step(item);
    }
    actions.exhausted();
  } finally {
    if (${condition}) ${awaited}actions.cleanup();
  }
  return actions.done();
}`;
};
const retainedSource = retainedFinally('retainedFinallyAsync', true, 'batch') +
  retainedFinally('retainedFinallyType', true, 'typeof batch === "number"') +
  retainedFinally('retainedFinallySync', false, 'batch');

const scratch = mkdtempSync(join(tmpdir(), 'abcd-nested-iterator-break-'));
try {
  const harness = fileURLToPath(new URL('./completion_ports.mjs', import.meta.url));
  let comparisons = 0;
  for (const [name, content, levels] of [['nested_break', source, [1, 2]],
    ['local_handlers', localHandlers, [0, 1, 2]],
    ['after_ordinary_try', siblingSource, [0, 1, 2]], ['single_transfer', singleSource, [0, 1, 2]],
    ['retained_finally', retainedSource, [0, 1, 2]], ['linked_reentry', linkedSource, [0, 1, 2]]]) {
    const input = join(scratch, name + '.js');
    writeFileSync(input, content);
    for (const level of levels) {
      const output = join(scratch, `${name}-O${level}`);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=18',
        `--opt-level=${level}`, `--output=${abc}`, input]);
      if (content === singleSource && ports)
        execFileSync(ports, [abc, 'singleThrowSibling', '0', 'no-transfer']);
      execFileSync(engine, [abc, output, '--value-source', '--workers', '8', '--debug-artifacts']);
      const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const [record] = manifest.records.filter(row => row.source_status !== 2);
      assert.equal(record.source_complete, true, `${name} O${level} ${JSON.stringify(record.source_failure)}`);
      const result = JSON.parse(execFileSync(process.execPath,
        [harness, input, join(output, record.source)], {encoding: 'utf8'}));
      comparisons += result.cases;
    }
  }
  console.log(`${comparisons} nested iterator behavior comparisons`);
} finally {
  rmSync(scratch, {recursive: true, force: true});
}
