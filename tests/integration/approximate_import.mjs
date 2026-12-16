// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync, spawnSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join, relative} from 'node:path';
import vm from 'node:vm';
import {linkFixture} from './fixture_link.mjs';

const [structure, semantic, fixtures] = process.argv.slice(2);
const root = mkdtempSync(join(tmpdir(), 'abcd-approximate-import-'));
const note = /\/\* 近似恢复 \(APPROXIMATE\): [^*]+\*\/ /g;

// In these SDK fixtures the external read is followed by its four-byte
// guard, with an intervening accumulator spill at O2. Keep the second
// original guard and the unrelated local-export guard.
function withoutImportGuards(original) {
  const abc = Buffer.from(original);
  const guards = [];
  for (let at = 4; at + 4 <= abc.length; ++at) {
    if (abc[at] !== 0xfe || abc[at + 1] !== 0x09) continue;
    const load = abc[at - 2] === 0x61 ? at - 4 : at - 2;
    if (abc[load] === 0x7e && abc[load + 1] === 0) guards.push(at);
  }
  assert.equal(guards.length, 4);
  for (const at of [guards[0], guards[2], guards[3]]) abc.fill(0xd5, at, at + 4);
  let low = 1, high = 0;
  for (const byte of abc.subarray(12)) {
    low = (low + byte) % 65521;
    high = (high + low) % 65521;
  }
  abc.writeUInt32LE(((high << 16) | low) >>> 0, 8);
  return abc;
}

function recover(abc, name, expectApproximate) {
  const out = join(root, name);
  const report = JSON.parse(execFileSync(structure, [abc, out, '--workers', '8', '--debug-artifacts'],
    {encoding: 'utf8'}));
  assert.equal(report.counts.records, 5);
  const rows = JSON.parse(readFileSync(join(out, 'manifest.json'), 'utf8')).records;
  const exporter = rows.find(row => row.planned_source.includes('exporter'));
  const reader = rows.find(row => row.planned_source.includes('reader'));
  assert.equal(exporter.source_status, 0, JSON.stringify(exporter));
  assert.equal(reader.source_status, expectApproximate ? 5 : 0, JSON.stringify(reader));
  assert.equal(reader.source_complete, !expectApproximate);
  assert.equal(reader.source_approximate, expectApproximate ? true : undefined);
  assert.equal(reader.incomplete_source, undefined);
  const readerSource = reader.source ?? reader.approximate_source;
  const text = readFileSync(join(out, readerSource), 'utf8');
  const metadata = JSON.parse(readFileSync(join(out, reader.metadata), 'utf8'));
  const entry = metadata.methods.find(method => method.runtime_name === 'func_main_0');
  assert.ok(entry);
  const inspected = JSON.parse(execFileSync(semantic, [abc, String(entry.entity), '--record-source'],
    {encoding: 'utf8'}));
  assert.equal(inspected.source_complete, !expectApproximate);
  assert.equal(inspected.source_approximate, reader.source_approximate);
  assert.equal(inspected.source, text);
  return {reader: text, exporter: readFileSync(join(out, exporter.source), 'utf8'),
    readerPath: relative('sources', readerSource)};
}

async function observe({reader, exporter}) {
  const context = vm.createContext({});
  const readerModule = new vm.SourceTextModule(reader, {context});
  // Enter the cycle through the exporter. The reader has already installed
  // its functions when this probe runs, but the exporter has not set table.
  const exporterModule = new vm.SourceTextModule(`
    import * as reader from "approx_reader";
    function errorName(fn) {
      try { fn(0); } catch (error) { return error.name; }
    }
    globalThis.early = [errorName(reader.read), errorName(reader.guarded), reader.caught(0)];
    globalThis.earlyAsync = reader.later(0).then(() => null, error => error.name);
    ${exporter}
  `, {context});
  await linkFixture(exporterModule, name => {
    if (name === 'approx_reader') return readerModule;
    assert.equal(name, 'approx_exporter');
    return exporterModule;
  });
  await exporterModule.evaluate();
  assert.deepEqual(Array.from(context.early), Array(3).fill('ReferenceError'));
  assert.equal(await context.earlyAsync, 'ReferenceError');
  const {read, guarded, caught, later} = readerModule.namespace;
  assert.deepEqual([read(0), guarded(0), caught(1), await later(1)], [7, 7, 11, 11]);
  exporterModule.namespace.update(23);
  assert.deepEqual([read(0), guarded(0), caught(1), await later(1)], [23, 23, 19, 19]);
}

try {
  for (const opt of [0, 1, 2]) {
    const fixture = join(fixtures, 'import-O' + opt + '.abc');
    const raw = join(root, 'raw-O' + opt + '.abc');
    writeFileSync(raw, withoutImportGuards(readFileSync(fixture)));
    const exact = recover(fixture, 'guarded-O' + opt, false);
    const approximate = recover(raw, 'raw-O' + opt, true);
    assert.equal([...approximate.reader.matchAll(note)].length, 3);
    assert.equal(approximate.reader.replaceAll(note, ''), exact.reader);
    assert.equal(approximate.exporter, exact.exporter);
    assert.doesNotMatch(approximate.reader, /INCOMPLETE/);
    await observe(approximate);
    const env = {...process.env};
    delete env.ABCD_DEBUG_ARTIFACTS;
    const release = JSON.parse(execFileSync(structure, [raw, join(root, 'release-O' + opt), '--workers', '8'],
      {encoding: 'utf8', env}));
    assert.deepEqual(release.counts, {written: 1, incomplete: 0, approximate: 1, skipped: 3});
    const strict = join(root, 'strict-O' + opt);
    const checked = spawnSync(structure, ['decompile', raw, '-o', strict, '-j8', '--json',
      '--require-complete'], {encoding: 'utf8', env});
    assert.equal(checked.status, 3, checked.stderr);
    const {recovery} = JSON.parse(checked.stdout);
    assert.deepEqual(recovery, {selected: 5, complete: 1, incomplete: 0, approximate: 1,
      structural_only: 3, without_source: 0});
    assert.equal(readFileSync(join(strict, approximate.readerPath), 'utf8'), approximate.reader);
  }
} finally {
  rmSync(root, {recursive: true, force: true});
}
