// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, compiler, merge, buildDirectory] = process.argv.slice(2);
const directory = mkdtempSync(join(buildDirectory, 'abcd-phased-try-entry-'));
const select = 'const dark = source.read() ?? false;';
const branch = 'if (dark) return source.dark(); return source.light();';
const handled = (body) => `try { ${body} } catch (e) { return source.caught(e); }`;
const cases = {
  outside: `${select} ${handled(branch)}`,
  inside: handled(`${select} ${branch}`),
  ordinary: `${select} ${branch}`,
  copied: `${select} ${handled(`const copy = dark; source.observe(copy); ${branch}`)}`,
  fallback: `const dark = source.read() ?? source.fallback(); ${handled(branch)}`,
  explicit: `let dark = source.read(); if (dark === null || dark === undefined) dark = false; ${handled(branch)}`,
  terminal: `${select} ${handled('if (dark) { source.dark(); return; } source.light();')}`,
  terminalValue: `let value = 1;
    try { value = source.read(); source.observe(value); return value ?? 1; }
    catch (e) { source.caught(e); return value; }`,
  terminalExplicit: `let value = 1;
    try {
      value = source.read(); source.observe(value);
      if (value !== undefined && value !== null) return value;
      return 1;
    } catch (e) { source.caught(e); return value; }`,
  conditional: `${select} ${handled(`if (dark) { if (source.flag()) return source.dark(); return source.light(); }
    if (source.flag()) return source.light(); return source.dark();`)}`,
  captured: `${select} ${handled('if (dark) return source.dark(() => dark); return source.light(() => dark);')}`,
  nested: `${select} try { ${handled(branch)} } catch (e) { return source.outer(e); }`,
  exit: `let dark; ${handled('dark = source.read() ?? false;')} ${branch}`,
  handler: `try { source.start(); return source.dark(); } catch (e) { ${select} ${branch} }`,
};
const asModule = (body) => `export function run(source) { ${body} }\n`;
const store = `const selected = source.read() ?? fallback;
  try { source.result = selected?.open(source.argument()); }
  catch (error) { return source.caught(error); }`;
const cellCases = {
  localCell: `export function run(source, value) {
    let fallback = value;
    source.keep(() => fallback);
    ${store}
  }`,
  moduleCell: `let fallback;
  export function run(source, value) {
    fallback = value;
    ${store}
  }`,
  cellTdz: `export function run(source, value, early) {
    class Target {
      run(source, value) {
        const opts = {key: 1};
        const selected = source.context().read('key') ?? fallback;
        try { this.result = selected?.open(opts, {callback() { return value; }}); }
        catch (error) { return source.caught(error); }
      }
    }
    if (early) return new Target().run(source, value);
    let fallback = value;
    return new Target().run(source, value);
  }`,
};

function observe(run, input, failure, flag) {
  const events = [];
  const marker = {};
  const hit = (name, value) => {
    events.push(name);
    if (name === failure) throw marker;
    return value;
  };
  const branch = (name, callback) => {
    const result = hit(name, name);
    if (callback) events.push(['capture', callback()]);
    return result;
  };
  const source = {
    get read() { return hit('get read', function () { assert.equal(this, source); return hit('call read', input); }); },
    fallback() { return hit('fallback', true); },
    start() { return hit('start'); },
    observe(value) { hit('observe'); events.push(['value', value]); },
    flag() { return hit('flag', flag); },
    dark: callback => branch('dark', callback),
    light: callback => branch('light', callback),
    caught(error) { assert.equal(error, marker); return hit('caught', 'caught'); },
    outer(error) { assert.equal(error, marker); return hit('outer', 'outer'); },
  };
  try { return {events, value: run(source)}; }
  catch (error) { assert.equal(error, marker); return {events, thrown: true}; }
}

function observeCell(run, input, failure, hasFallback, early) {
  const events = [];
  const marker = {};
  const hit = (name, value) => {
    events.push(name);
    if (name === failure) throw marker;
    return value;
  };
  const receiver = (label) => ({
    get open() {
      return hit(`get ${label}`, function (arg, opts) {
        assert.equal(this, obj[label]);
        hit(`call ${label}`);
        events.push(['args', arg, opts?.callback() === obj.fallback]);
        return label;
      });
    },
  });
  const obj = {primary: receiver('primary'), fallback: hasFallback ? receiver('fallback') : null};
  const source = {
    get read() { return hit('get read', () => hit('call read', input ? obj.primary : null)); },
    context() { return hit('context', this); },
    keep(callback) { hit('keep'); assert.equal(callback(), obj.fallback); },
    argument() { return hit('argument', 17); },
    set result(value) { hit('store'); events.push(['result', value]); },
    caught(error) {
      if (error instanceof ReferenceError) return hit('caught TDZ', 'caught TDZ');
      assert.equal(error, marker);
      return hit('caught', 'caught');
    },
  };
  try { return {events, value: run(source, obj.fallback, early)}; }
  catch (error) {
    if (error instanceof ReferenceError) return {events, thrown: 'TDZ'};
    assert.equal(error, marker);
    return {events, thrown: 'marker'};
  }
}

try {
  const original = {};
  const modules = {...Object.fromEntries(Object.entries(cases).map(([name, body]) => [name, asModule(body)])),
    ...cellCases};
  for (const [name, source] of Object.entries(modules)) {
    const input = join(directory, `${name}.js`);
    writeFileSync(input, source);
    original[name] = (await import('data:text/javascript,' + encodeURIComponent(source))).run;
  }
  const failures = [undefined, 'get read', 'call read', 'fallback', 'start', 'observe', 'flag', 'dark', 'light', 'caught'];
  const values = [null, undefined, false, true, '', 0, NaN, 17, Symbol('kept')];
  let comparisons = 0;
  for (const level of [0, 1, 2]) {
    const protos = [];
    for (const name of Object.keys(modules)) {
      const proto = join(directory, `${name}-O${level}.protoBin`);
      execFileSync(compiler, ['--module', '--merge-abc', '--target-api-version=24',
        `--opt-level=${level}`, `--record-name=&fixture/${name}&1.0.0`, `--source-file=${name}.js`,
        '--outputProto', proto, join(directory, `${name}.js`)]);
      protos.push(proto);
    }
    const list = join(directory, 'modules.list');
    writeFileSync(list, protos.join('\n') + '\n');
    const bundle = `entry-selection-O${level}.abc`;
    execFileSync(merge, ['--input', `@${list}`, '--output', bundle, '--outputFilePath', directory]);
    const target = join(directory, `O${level}`);
    const report = JSON.parse(execFileSync(engine, [join(directory, bundle), target,
      '--debug-artifacts', '--workers', '8'], {encoding: 'utf8'}));
    assert.equal(report.workers, 8);
    const {records} = JSON.parse(readFileSync(join(target, 'manifest.json')));
    const found = new Set();
    for (const record of records) {
      const metadata = JSON.parse(readFileSync(join(target, record.metadata)));
      const name = /^L&fixture\/(.*)&1\.0\.0;$/.exec(metadata.descriptor)?.[1];
      if (!name) continue;
      assert.ok(original[name] && !found.has(name), metadata.descriptor);
      found.add(name);
      assert.equal(record.source_status, 0, `O${level}/${name}: ${JSON.stringify(record.source_failure)}`);
      const {run} = await import(pathToFileURL(join(target, record.source)));
      if (Object.hasOwn(cellCases, name)) {
        const cellFailures = [undefined, 'get read', 'call read', 'argument', 'get primary', 'get fallback',
          'call primary', 'call fallback', 'store'];
        for (const input of [false, true]) for (const hasFallback of [false, true]) {
          for (const failure of cellFailures) for (const early of name === 'cellTdz' ? [false, true] : [false]) {
            assert.deepEqual(observeCell(run, input, failure, hasFallback, early),
              observeCell(original[name], input, failure, hasFallback, early),
              `O${level}/${name}/${input}/${hasFallback}/${failure}/${early}`);
            ++comparisons;
          }
        }
        if (name === 'cellTdz') {
          const {events, thrown} = observeCell(run, false, undefined, true, true);
          assert.equal(thrown, 'TDZ');
          assert.deepEqual(events, ['context', 'get read', 'call read']);
        }
        continue;
      }
      for (const value of values) for (const failure of failures) for (const flag of [false, true]) {
        assert.deepEqual(observe(run, value, failure, flag), observe(original[name], value, failure, flag),
          `O${level}/${name}/${String(value)}/${failure}/${flag}`);
        ++comparisons;
      }
      if (name === 'outside' || name === 'inside') for (const failure of ['get read', 'call read']) {
        const expected = name === 'inside' ? {value: 'caught'} : {thrown: true};
        const {events, ...actual} = observe(run, null, failure, false);
        assert.deepEqual(actual, expected, `${name}/${failure}: ${events}`);
      }
    }
    assert.equal(found.size, Object.keys(modules).length);
  }
  console.log(`${comparisons} protected-entry selection behavior comparisons`);
} finally {
  rmSync(directory, {recursive: true, force: true});
}
