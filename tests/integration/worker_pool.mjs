// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {spawn} from 'node:child_process';

// Bounded concurrency for independent graph-worker batches. Each request
// still runs in its own fresh Node process with its own timeout; only the
// number of processes alive at once changes. ABCD_GRAPH_WORKERS (default 1,
// the original sequential behavior) is set per test in CMakeLists.txt next
// to a matching CTest PROCESSORS reservation, so `ctest -j` accounts for it.
export function graphWorkers() {
  const value = Number(process.env.ABCD_GRAPH_WORKERS ?? 1);
  assert.ok(Number.isSafeInteger(value) && value >= 1 && value <= 64, 'ABCD_GRAPH_WORKERS');
  return value;
}

// Runs `node ...args` with `input` on stdin and parses stdout as JSON. Same
// contract as execFileSync(..., {input, timeout, maxBuffer}): a non-zero
// exit, signal, timeout or oversized output rejects with stderr attached.
export function runWorker(args, input, {timeout = 60_000, maxBuffer = 8 * 1024 * 1024} = {}) {
  return new Promise((resolve, reject) => {
    const child = spawn(process.execPath, args, {stdio: ['pipe', 'pipe', 'pipe']});
    const out = [], err = [];
    let size = 0, failure;
    const fail = error => { if (!failure) { failure = error; child.kill('SIGKILL'); } };
    const timer = setTimeout(() => fail(new Error(`worker timed out after ${timeout} ms`)), timeout);
    child.stdout.on('data', chunk => {
      size += chunk.length;
      if (size > maxBuffer) fail(new Error(`worker stdout exceeded ${maxBuffer} bytes`));
      else out.push(chunk);
    });
    child.stderr.on('data', chunk => err.push(chunk));
    child.on('error', fail);
    child.on('close', (code, signal) => {
      clearTimeout(timer);
      const stderr = Buffer.concat(err).toString('utf8');
      if (!failure && (code !== 0 || signal)) failure = new Error(`worker exited with ${signal ?? code}`);
      if (failure) { failure.stderr = stderr; failure.message += stderr ? `\n${stderr}` : ''; reject(failure); return; }
      try { resolve(JSON.parse(Buffer.concat(out).toString('utf8'))); } catch (error) { error.stderr = stderr; reject(error); }
    });
    child.stdin.on('error', () => {});  // A worker may exit before reading all input.
    child.stdin.end(input);
  });
}

// Maps `items` through `task` with at most `limit` in flight; results keep
// item order. The first rejection is reported after in-flight tasks settle.
export async function mapPool(items, task, limit = graphWorkers()) {
  const results = new Array(items.length);
  let next = 0, failure;
  const lane = async () => {
    while (failure === undefined && next < items.length) {
      const index = next++;
      try { results[index] = await task(items[index], index); } catch (error) { failure ??= error; }
    }
  };
  await Promise.all(Array.from({length: Math.min(limit, items.length)}, lane));
  if (failure !== undefined) throw failure;
  return results;
}
