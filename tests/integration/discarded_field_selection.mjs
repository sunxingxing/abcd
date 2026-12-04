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

function observe(render, custom, ready, failAt) {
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
      Object.defineProperty(target, 'applySize', {value() { throw new Error('replacement called'); }});
      return step(`window${++windowReads}`, window);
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
try {
  for (const [name, expression] of Object.entries(comparisons)) {
    const fixture = join(root, `${name}.mjs`);
    writeFileSync(fixture, source(expression));
    const {render: original} = await import(pathToFileURL(fixture));
    for (const opt of [0, 2]) {
      const abc = join(root, `${name}-O${opt}.abc`);
      const out = join(root, `${name}-O${opt}`);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=24',
        `--opt-level=${opt}`, `--output=${abc}`, fixture]);
      execFileSync(engine, [abc, out, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(out, 'manifest.json'), 'utf8'));
      const row = records.find(record => record.source_status !== 2);
      assert.equal(row?.source_status, 0, `${name} O${opt} ${JSON.stringify(row)}`);
      const {render} = await import(pathToFileURL(join(out, row.source)));
      for (const custom of [false, true]) for (const ready of [false, true]) {
        for (const failAt of [null, 'callee', 'custom', 'dimensions', 'ready1', 'ready2', 'ready3',
            'window1', 'window2', 'window3', 'width1', 'width2', 'width3',
            'number1', 'number2', 'number3', 'alternate', 'call']) {
          assert.deepEqual(observe(render, custom, ready, failAt), observe(original, custom, ready, failAt),
            `${name} O${opt}, custom=${custom}, ready=${ready}, failure=${failAt}`);
        }
      }
    }
  }
} finally {
  rmSync(root, {recursive: true, force: true});
}
