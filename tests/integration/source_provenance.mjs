// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {checkGeneratedPositions} from './source_header.mjs';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join, resolve} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, compiler] = process.argv.slice(2).map(p => resolve(p));
const root = mkdtempSync(join(process.cwd(), 'source-identity-'));
const cases = [
  ['&demo/src/A&1.0', 'A.js', 'demo', 'demo/src/A.mjs'],
  ['bundle&@scope/lib/src/B&2.0', 'B.js', '@scope/lib', '@scope/lib/src/B.mjs'],
  ['demo/a&b/C', 'C.js', 'plain', 'demo/a%26b/C.mjs'],
  ['&demo/src/D&', 'entry|demo|3.1|src/D.ets', 'demo', 'demo/src/D.mjs'],
  ['&kit/src/E&1', 'entry|kit|1|src/E.ts', 'kit', 'kit/src/E~r'],
  ['&kit/src/E&2', 'entry|kit|2|src/E.ts', 'kit', 'kit/src/E~r'],
  ['bundle&kit/src/F&4', 'entry|kit|5|src/F.ts', 'kit', 'kit/src/F.mjs'],
  ['&demo/甲&7', '甲.js', 'demo', 'demo/%e7%94%b2.mjs'],
  ['&demo/src/G&8', 'G.js', 'runtime', 'demo/src/G.mjs'],
];
const read = path => readFileSync(path, 'utf8');
try {
  const list = cases.map(([name, file, pkg], index) => {
    const src = join(root, 'unit' + index + '.js');
    writeFileSync(src, 'export const marker = ' + index + ';\n');
    return [src, name, 'module', file, pkg].join(';');
  });
  const entries = join(root, 'entries');
  writeFileSync(entries, list.join('\n') + '\n');
  const abc = join(root, 'input.abc');
  execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--output=' + abc, '@' + entries]);
  const run = (dest, ...args) => JSON.parse(execFileSync(engine,
    ['d', abc, '-o', join(root, dest), '-j', '8', '--json', ...args],
    {env: {...process.env, ABCD_CACHE_DIR: join(root, 'cache'), ABCD_DEBUG_ARTIFACTS: '0'}}));
  run('debug', '--debug-artifacts');
  run('cold');
  assert.equal(run('warm').record_cache_hits, cases.length);
  const manifest = JSON.parse(read(join(root, 'debug/manifest.json')));
  const build = execFileSync(engine, ['--version'], {encoding: 'utf8'}).trim();
  const rows = manifest.records.filter(r => r.source);
  assert.equal(rows.length, cases.length);
  const seen = new Set();
  for (const row of rows) {
    const path = join(root, 'debug', row.source);
    const text = read(path);
    const {marker} = await import(pathToFileURL(path).href);
    seen.add(marker);
    const [, , pkg, stem] = cases[marker];
    const expected = stem.endsWith('~r') ? stem + row.entity.toString(16).padStart(8, '0') + '.mjs' : stem;
    assert.equal(row.source, 'sources/' + expected);
    assert.equal(read(join(root, 'cold', expected)), text);
    assert.equal(read(join(root, 'warm', expected)), text);
    const packageName = marker === 8 ? 'demo' : pkg;
    const header = text.slice(0, text.indexOf('\n\n') + 2);
    assert.ok(header.startsWith(`// Decompiled with: ${build}\n// ABC version: ${manifest.abc_version.join('.')}\n`), text);
    assert.ok(header.includes('// Package: "' + packageName + '"'), text);
    assert.equal(text.indexOf('//', header.length), -1, text);
    assert.ok(!row.metadata.includes('%26') || marker === 2, row.metadata);
    if (marker === 7) assert.ok(text.includes('// Module: "demo/甲"'));
    if (marker === 8) assert.ok(text.includes('// Runtime package: "runtime"'));
    if (marker === 0) assert.ok(text.includes('// Source file: "A.js"'));
    const language = marker === 3 ? 'ArkTS' : [4,5,6].includes(marker) ? 'TypeScript' : 'JavaScript';
    assert.ok(text.includes('// Source language: "' + language + '"'), text);
    if (marker === 1) assert.ok(text.includes('// Bundle: "bundle"'));
    if (marker === 2) assert.doesNotMatch(header, /(?:Package|Module) version:/);
    if (marker === 3) assert.ok(text.includes('// Source file: "src/D.ets"'));
    const version = ['1.0', '2.0', null, '3.1', '1', '2', '5', '7', '8'][marker];
    if (version) assert.ok(text.includes('// Package version: "' + version + '"'), text);
    if (marker === 6) assert.ok(text.includes('// Module version: "4"'));
    const spans = JSON.parse(read(join(root, 'debug', row.entry_positions))).positions;
    checkGeneratedPositions(text, spans);
  }
  assert.equal(seen.size, cases.length);
} finally {
  rmSync(root, {recursive: true, force: true});
}
