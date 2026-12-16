// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import { execFileSync, spawnSync } from 'node:child_process';
import { createRequire } from 'node:module';
import { mkdtempSync, readdirSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { pathToFileURL } from 'node:url';
import { runInNewContext } from 'node:vm';

const [engine, compiler] = process.argv.slice(2);
const directory = mkdtempSync(join(tmpdir(), 'abcd-bundle-entry-'));
const script = `var abcdBundleCount = 3;
function abcdBundleAdd(step) {
  abcdBundleCount = abcdBundleCount + step;
  return abcdBundleCount;
}
globalThis.bundleResult = abcdBundleAdd(6);`;
const common = `const factor = 3;
exports.twice = value => value * factor;`;
const moduleSource = 'export const marker = 3;';

try {
  for (const [name, source, flags, stem] of [
    ['script', script, [], '_ESSlotNumberAnnotation'],
    ['common', common, ['--commonjs'], 'common'],
    ['module', moduleSource, ['--module'], 'module'],
  ]) for (const level of [0, 1, 2]) {
    const input = join(directory, stem + '.js');
    const abc = join(directory, name + level + '.abc');
    const output = join(directory, name + level);
    writeFileSync(input, source);
    execFileSync(compiler, [...flags, '--extension=js', `--opt-level=${level}`, `--output=${abc}`, input]);
    execFileSync(engine, [abc, output, '--debug-artifacts', '--workers', '8']);
    const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
    assert.equal(manifest.packaging, 1);
    const programs = manifest.records.filter(record => record.source_status !== 2);
    assert.equal(programs.length, 1);
    const record = programs[0];
    const metadata = JSON.parse(readFileSync(join(output, record.metadata), 'utf8'));
    assert.equal(record.source_path_origin, 2);
    if (name === 'module') {
      assert.equal(record.source_status, 5);
      assert.equal(record.source_approximate, true);
      assert.equal(record.source_complete, false);
      assert.equal(record.bundle_descriptor_required, true);
      assert.equal(record.source, undefined);
      assert.equal(metadata.module_status, 'bundle_ownership_unresolved');
      const candidate = join(output, record.approximate_source);
      const text = readFileSync(candidate, 'utf8');
      assert.match(text, /APPROXIMATE.*[Bb]undle/);
      const original = await import(`data:text/javascript,${encodeURIComponent(source)}`);
      assert.equal((await import(pathToFileURL(candidate).href)).marker, original.marker);
      for (const strict of [false, true]) {
        const dest = join(directory, `source-${level}-${strict}`);
        const run = spawnSync(engine, ['d', abc, '-o', dest, '-j', '8', '--json', '--performance-summary',
          ...(strict ? ['--require-complete'] : [])], {
          encoding: 'utf8',
          env: { ...process.env, ABCD_DEBUG_ARTIFACTS: '0', ABCD_CACHE_DIR: join(directory, 'cache') },
        });
        assert.equal(run.status, strict ? 3 : 0, run.stderr);
        const report = JSON.parse(run.stdout);
        assert.equal(report.recovery.approximate, 1);
        assert.equal(report.recovery.complete, 0);
        assert.equal(report.performance.record_cache_enabled, false);
        assert.equal(readFileSync(join(dest, 'module.mjs'), 'utf8'), text);
      }
      const loaded = join(directory, `anonymous${level}`);
      execFileSync(engine, [abc, loaded, '--debug-artifacts', '--bundle-anonymous-buffer']);
      const recoveredManifest = JSON.parse(readFileSync(join(loaded, 'manifest.json'), 'utf8'));
      const recovered = recoveredManifest.records.find(candidate => candidate.entity === record.entity);
      assert.equal(recovered.source_status, 0, JSON.stringify(recovered));
      assert.equal(recovered.bundle_descriptor_required, undefined);
      const result = await import(pathToFileURL(join(loaded, recovered.source)).href);
      assert.equal(result.marker, original.marker);

      const named = join(directory, `named${level}`);
      execFileSync(engine, [abc, named, '--debug-artifacts', '--bundle-descriptor', input]);
      const namedManifest = JSON.parse(readFileSync(join(named, 'manifest.json'), 'utf8'));
      const excluded = namedManifest.records.find(candidate => candidate.entity === record.entity);
      const namedMetadata = JSON.parse(readFileSync(join(named, excluded.metadata), 'utf8'));
      assert.equal(namedMetadata.module, null);
      assert.equal(namedMetadata.module_status, undefined);
      assert.equal(excluded.approximate_source, undefined);
      assert.notEqual(excluded.source_status, 0);
      continue;
    }
    assert.equal(record.source_status, 0, JSON.stringify(record));
    assert.equal(metadata.module, null);
    assert.equal(metadata.module_status, undefined);
    assert.equal(metadata.common_js, name === 'common');
    const recovered = join(output, record.source);
    if (name === 'script') {
      assert.equal(record.source_language, 'javascript-script');
      assert.equal(record.source, `sources/${stem}.js`);
      const observe = text => {
        const globals = {};
        runInNewContext(text, globals);
        return [globals.abcdBundleCount, globals.bundleResult, globals.abcdBundleAdd(2)];
      };
      assert.deepEqual(observe(readFileSync(recovered, 'utf8')), observe(script));
      if (level === 0) {
        const formal = join(directory, 'formal');
        execFileSync(engine, [abc, formal], { env: { ...process.env, ABCD_DEBUG_ARTIFACTS: '0' } });
        assert.deepEqual(readdirSync(formal), [stem + '.js']);
        assert.deepEqual(readFileSync(join(formal, stem + '.js')), readFileSync(recovered));
      }
    } else {
      assert.equal(record.source_language, 'javascript-commonjs');
      assert.equal(record.source, 'sources/common.cjs');
      const require = createRequire(import.meta.url);
      assert.deepEqual([-7, 0, 12].map(require(recovered).twice), [-21, 0, 36]);
    }
  }
} finally {
  rmSync(directory, { recursive: true, force: true });
}
