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
  conditional: `${select} ${handled(`if (dark) { if (source.flag()) return source.dark(); return source.light(); }
    if (source.flag()) return source.light(); return source.dark();`)}`,
  captured: `${select} ${handled('if (dark) return source.dark(() => dark); return source.light(() => dark);')}`,
  nested: `${select} try { ${handled(branch)} } catch (e) { return source.outer(e); }`,
  exit: `let dark; ${handled('dark = source.read() ?? false;')} ${branch}`,
  handler: `try { source.start(); return source.dark(); } catch (e) { ${select} ${branch} }`,
};
const asModule = (body) => `export function run(source) { ${body} }\n`;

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

try {
  const original = {};
  for (const [name, body] of Object.entries(cases)) {
    const input = join(directory, `${name}.js`);
    const source = asModule(body);
    writeFileSync(input, source);
    original[name] = (await import('data:text/javascript,' + encodeURIComponent(source))).run;
  }
  const failures = [undefined, 'get read', 'call read', 'fallback', 'start', 'observe', 'flag', 'dark', 'light', 'caught'];
  const values = [null, undefined, false, true, '', 0, NaN, 17, Symbol('kept')];
  let comparisons = 0;
  for (const level of [0, 2]) {
    const protos = [];
    for (const name of Object.keys(cases)) {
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
    assert.equal(found.size, Object.keys(cases).length);
  }
  console.log(`${comparisons} protected-entry selection behavior comparisons`);
} finally {
  rmSync(directory, {recursive: true, force: true});
}
