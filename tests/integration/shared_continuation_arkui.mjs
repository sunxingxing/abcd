// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {spawnSync} from 'node:child_process';
import {createHash} from 'node:crypto';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {createContext, SourceTextModule, SyntheticModule} from 'node:vm';

const [tool, abc, normalizedSource] = process.argv.slice(2);
const digest = file => createHash('sha256').update(readFileSync(file)).digest('hex');
assert.equal(digest(abc), '854fb0d9bbc1df0e0e9b2ab4b0b5adedaf78831561dbe8692e323128f572ba9e');
assert.equal(digest(normalizedSource), 'f654fc22a9a885424017fab226182a903ed291754003de145222c9088d545507');
const entity = 9550;
const scratch = mkdtempSync(join(tmpdir(), 'abcd-shared-arkui-'));
const output = join(scratch, 'output');
try {
  const selector = join(scratch, 'selector.txt');
  writeFileSync(selector, `${entity}\n`);
  const run = spawnSync(tool, [abc, output, '--value-source', '--entities', selector],
    {encoding: 'utf8', timeout: 60_000});
  assert.equal(run.status, 0, run.stderr);
  const manifest = JSON.parse(readFileSync(join(output, 'manifest.json')));
  const record = manifest.records.find(entry => entry.entity === entity);
  assert.ok(record.source_complete, JSON.stringify(record));
  const source = readFileSync(join(output, record.source), 'utf8');
  const noop = () => {};
  const trace = [];
  const component = new Proxy({}, {get: () => noop});
  const If = {create: () => trace.push('if:create'), pop: () => trace.push('if:pop')};
  const NavDestination = new Proxy({create: body => body()}, {
    get: (target, name) => target[name] ?? noop,
  });
  const SymbolGlyph = {create: () => trace.push('glyph:create'), fontSize: noop};
  const context = createContext({ViewPU: class {}, If, NavDestination, SymbolGlyph,
    Column: component, Row: component, Text: component, Progress: component, Button: component,
    RichEditor: component, PasteButton: component,
    AppStorage: {get: () => ({getHostContext: () => ({distributedFilesDir: '/test'})})}});
  const constants = {FULL_PERCENT: '100%'};
  const module = new SourceTextModule(source, {context});
  await module.link(specifier => {
    const fromConstants = specifier.endsWith('/CommonConstants');
    const exportName = fromConstants ? 'CommonConstants' : 'default';
    return new SyntheticModule([exportName], function () {
      this.setExport(exportName, fromConstants ? constants : {});
    }, {context});
  });
  await module.evaluate();
  const error = {};
  let cases = 0;
  for (const progress of [100, 99, '100', NaN]) {
    for (const schedule of ['eager', 'queued', 'throw']) {
      trace.length = 0;
      const waiting = [];
      let inBranch = false;
      const selected = progress === 100 ? 0 : 1;
      const context = {
        progressInfo: progress,
        observeComponentCreation2(callback, type) {
          if (type === NavDestination || type === If || (type === SymbolGlyph && inBranch))
            callback(0, true);
        },
        ifElseBranchUpdateFunction(index, callback) {
          assert.equal(this, context);
          trace.push(['register', index]);
          const invoke = () => {
            trace.push(['invoke', index]);
            inBranch = true;
            try { callback(); } finally { inBranch = false; }
          };
          if (schedule === 'throw') throw error;
          if (schedule === 'eager') invoke();
          else waiting.push(invoke);
        },
      };
      const render = () => module.namespace.ProgressBar.prototype.initialRender.call(context);
      if (schedule === 'throw') assert.throws(render, value => value === error);
      else render();
      const selectedTrace = [['invoke', selected], ...(selected === 0 ? ['glyph:create'] : [])];
      const expected = ['if:create', ['register', selected],
        ...(schedule === 'eager' ? selectedTrace : []), ...(schedule === 'throw' ? [] : ['if:pop'])];
      if (schedule === 'queued') {
        assert.equal(waiting.length, 1);
        context.progressInfo = progress === 100 ? 0 : 100;
        waiting[0]();
        waiting[0]();
        expected.push(...selectedTrace, ...selectedTrace);
      }
      assert.deepEqual(trace, expected);
      ++cases;
    }
  }
  console.log(JSON.stringify({entity, cases}));
} finally {
  rmSync(scratch, {recursive: true, force: true});
}
