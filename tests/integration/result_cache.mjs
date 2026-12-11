// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import {createHash} from 'node:crypto';
import {existsSync, mkdirSync, readdirSync, readFileSync, renameSync, writeFileSync} from 'node:fs';
import {dirname, join, resolve} from 'node:path';
import {fileURLToPath} from 'node:url';

// Memoizes a pure whole-graph differential. Its verdict is a function of the
// emitted sources, the paired reference, the case parameters and the harness
// code, so identical inputs cannot change the result. The key covers the
// harness modules reachable from the entry script plus the Node version; any
// edit to one of them invalidates its entries. The exporter itself still runs
// on every invocation, and only a passing verdict is ever stored.
// ABCD_TEST_CACHE=off forces recomputation (milestone runs).
const here = dirname(fileURLToPath(import.meta.url));

function directoryDigest(hash) {
  for (const name of readdirSync(here).filter(name => name.endsWith('.mjs')).sort())
    hash.update(name).update('\0').update(readFileSync(join(here, name))).update('\0');
}

// Harness code references other harness code only through string-literal
// relative paths: static and dynamic imports and `new URL('./x.mjs',
// import.meta.url)` workers. Follow all such literals transitively (a
// superset of the real dependencies). A computed module or worker path
// cannot be followed, so such a closure is reported as null and the key falls
// back to the whole harness directory. Data files are verdict inputs (the
// sources/reference in the key) or hash-checked by the harness, as before.
const relative = /(['"])(\.{1,2}\/[^'"\n]+?\.(?:mjs|js|json))\1/g;
const computed = /(?:\bimport|\bnew URL|\bnew Worker)\(\s*(?![\s'"])/;
export function harnessClosure(entry) {
  const seen = new Set(), queue = [resolve(entry), fileURLToPath(import.meta.url)];
  while (queue.length) {
    const file = queue.shift();
    if (seen.has(file)) continue;
    seen.add(file);
    const text = readFileSync(file, 'utf8');
    if (!file.endsWith('.json') && computed.test(text)) return null;
    // A literal naming no file (e.g. in a comment) cannot be a dependency.
    for (const [, , path] of text.matchAll(relative)) {
      const target = resolve(dirname(file), path);
      if (existsSync(target)) queue.push(target);
    }
  }
  return [...seen].sort();
}
function harnessDigest(entry) {
  const hash = createHash('sha256');
  const files = harnessClosure(entry);
  if (!files) directoryDigest(hash);
  else for (const file of files) hash.update(file.slice(here.length)).update('\0').update(readFileSync(file)).update('\0');
  return hash.digest('hex');
}

export async function cachedVerdict({tool, name, inputs}, compute) {
  const disabled = process.env.ABCD_TEST_CACHE === 'off';
  const key = createHash('sha256').update(JSON.stringify({
    name, inputs, harness: harnessDigest(process.argv[1]), node: process.version,
  })).digest('hex');
  const directory = join(dirname(tool), 'test-cache', name);
  const file = join(directory, key + '.json');
  if (!disabled) {
    try {
      return {...JSON.parse(readFileSync(file, 'utf8')), cached: true};
    } catch {}
  }
  const verdict = await compute();
  mkdirSync(directory, {recursive: true});
  const temporary = `${file}.${process.pid}.tmp`;
  writeFileSync(temporary, JSON.stringify(verdict));
  renameSync(temporary, file);
  return {...verdict, cached: false};
}
