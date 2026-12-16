// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, compiler] = process.argv.slice(2);
const comparisons = {
  shortCircuit: 'view.ready && view.window.width >= 4',
  bothArms: 'view.ready ? view.window.width >= 4 : view.alternate',
  consecutive: 'view.ready && view.window.width >= 4, view.ready && view.window.width >= 4',
};
const source = expression => `export function render(target, view) {
  return target.applySize(view.isCustom() ? view.getCustom().dimensions : {
    bottom: view.ready && view.window.width >= 4 ? 48 : 14,
    left: 24,
    right: (${expression}, 24),
  });
}`;

const optionalComparison = 'view.window?.width >= 4';
const optionalFields = {
  between: `left: ${optionalComparison} ? 48 : 14, bottom: (${optionalComparison}, 24),
    right: ${optionalComparison} ? 16 : 12`,
  consecutiveOptional: `left: ${optionalComparison} ? 48 : 14,
    bottom: (${optionalComparison}, ${optionalComparison}, 24), right: ${optionalComparison} ? 16 : 12`,
  last: `left: ${optionalComparison} ? 48 : 14, bottom: (${optionalComparison}, 24)`,
  singleDiscarded: `left: 8, bottom: (${optionalComparison}, 24), right: 12`,
};
const cases = Object.entries(comparisons).map(([name, expression]) => ({name, text: source(expression)}));
for (const [name, fields] of Object.entries(optionalFields)) {
  cases.push({name, optional: true, text: `export function render(target, view) {
    return target.applySize({${fields}});
  }`});
}
cases.push({name: 'beforeLookup', optional: true, text: `export function render(target, view) {
  ${optionalComparison};
  return target.applySize({${optionalFields.between}});
}`});

function observe(render, custom, ready, failAt, nullWindow = 0) {
  const effects = [];
  const fault = new Error('sentinel');
  let target;
  const step = (name, value) => {
    effects.push(name);
    if (name === failAt) throw fault;
    return value;
  };
  let numericReads = 0;
  let widthReads = 0;
  let windowReads = 0;
  const width = {[Symbol.toPrimitive]() { return step(`number${++numericReads}`, 5); }};
  const window = {get width() { return step(`width${++widthReads}`, width); }};
  const saved = function (sizes) {
    assert.equal(this, target);
    return step('call', sizes);
  };
  target = {
    get applySize() { return step('callee', saved); },
  };
  let readyCount = 0;
  const view = {
    isCustom() { return step('custom', custom); },
    getCustom() {
      return step('getCustom', {get dimensions() { return step('dimensions', {bottom: 0}); }});
    },
    get ready() { return step(`ready${++readyCount}`, ready); },
    get alternate() { return step('alternate', 0); },
    get window() {
      Object.defineProperty(target, 'applySize', {value(sizes) {
        assert.equal(this, target);
        return step('replacement', sizes);
      }});
      return step(`window${++windowReads}`, windowReads === nullWindow ? null : window);
    },
  };
  try {
    return {value: render(target, view), effects};
  } catch (error) {
    assert.equal(error, fault);
    return {threw: true, effects};
  }
}

const root = mkdtempSync(join(tmpdir(), 'abcd-discarded-field-'));
let comparisonsRun = 0;
try {
  for (const {name, text, optional} of cases) {
    const fixture = join(root, `${name}.mjs`);
    writeFileSync(fixture, text);
    const {render: original} = await import(pathToFileURL(fixture));
    for (const opt of [0, 1, 2]) {
      const abc = join(root, `${name}-O${opt}.abc`);
      const out = join(root, `${name}-O${opt}`);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=24',
        `--opt-level=${opt}`, `--output=${abc}`, fixture]);
      execFileSync(engine, [abc, out, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(out, 'manifest.json'), 'utf8'));
      const row = records.find(record => record.source_status !== 2);
      assert.equal(row?.source_status, 0, `${name} O${opt} ${JSON.stringify(row)}`);
      const {render} = await import(pathToFileURL(join(out, row.source)));
      const inputs = optional ? [0, 1, 2, 3, 4].map(nullWindow => [false, true, nullWindow]) :
        [[false, false], [false, true], [true, false], [true, true]];
      for (const [custom, ready, nullWindow] of inputs) {
        const expected = observe(original, custom, ready, null, nullWindow);
        for (const failAt of [null, ...new Set(expected.effects)]) {
          assert.deepEqual(observe(render, custom, ready, failAt, nullWindow),
            observe(original, custom, ready, failAt, nullWindow),
            `${name} O${opt}, custom=${custom}, ready=${ready}, nullWindow=${nullWindow}, failure=${failAt}`);
          ++comparisonsRun;
        }
      }
    }
  }
} finally {
  rmSync(root, {recursive: true, force: true});
}
console.log(JSON.stringify({comparisons: comparisonsRun}));
