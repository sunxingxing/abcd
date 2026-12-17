// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import {statSync} from 'node:fs';
import {join} from 'node:path';

export function optionalFiles(kind, paths) {
  for (const path of paths) {
    const info = statSync(path, {throwIfNoEntry: false});
    if (!info) {
      console.error(`Missing ${kind}: ${path}`);
      process.exit(77);
    }
    if (!info.isFile()) throw new Error(`Expected a regular file: ${path}`);
  }
}

export function cohortFile(root, config, cohort, index) {
  const base = process.env.ABCD_APP_SAMPLES
    ? join(process.env.ABCD_APP_SAMPLES, 'harmonysample')
    : join(root, config.roots[cohort.root]);
  return join(base, cohort.inputs[index].path);
}

export function sdkTool(name, fallback) {
  const path = process.env[name] || fallback;
  if (name.startsWith('ABCD_PINNED_') && process.env[name]) {
    if (!statSync(path).isFile()) throw new Error(`Invalid pinned tool: ${path}`);
    return path;
  }
  optionalFiles(name, [path]);
  return path;
}
