// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, compiler, disassembler] = process.argv.slice(2);
const directory = mkdtempSync(join(tmpdir(), 'abcd-caller-crossing-'));

function body(asynchronous, completion, outer = false, defaultLimit = false, returnRegistrationError = false) {
  const wait = asynchronous ? 'await ' : '';
  return `export ${asynchronous ? 'async ' : ''}function run(${defaultLimit ? 'limit = 5' : 'limit'}, register, fetch, onError, store) {
  const output = [];
  let position = 0, size = 1;
  ${outer ? 'try {' : ''}
  while (position < limit) {
    const step = size;
    const before = position;
    ${returnRegistrationError ? 'try { register(() => step + before); } catch (error) { return error; }'
                             : 'register(() => step + before);'}
    try {
      const values = ${wait}fetch(step, before);
      if (!values || !values.length) ${completion};
      output.push(...values);
      position += values.length;
      if (values.length < size) ${completion};
      if (size > 10) size = 2;
      else size *= 2;
    } catch (error) {
      ${wait}onError(error, step);
      if (error.retry) size = 1;
      else position += size;
    }
    store(before, step);
  }
  ${outer ? '} catch (outer) { await onError(outer, -1); }' : ''}
  return output;
}`;
}

function catchTable(bytes, assembly) {
  const [, item, code] = /^\.function[^\n]+#run\([^\n]*code offset: (0x[0-9a-f]+)\n([\s\S]*?)^}/m.exec(assembly);
  let at = Number(item);
  const read = () => {
    let value = 0, shift = 0;
    while (true) {
      const byte = bytes[at++];
      assert.ok(byte !== undefined && shift < 35);
      value += (byte & 127) * 2 ** shift;
      if (!(byte & 128)) return value;
      shift += 7;
    }
  };
  read();  // Local register count.
  read();  // Argument count.
  const length = read();
  const count = read();
  const instructions = at;
  at += length;
  const regions = [];
  for (let index = 0; index < count; ++index) {
    const begin = read();
    const lengthAt = at;
    const end = begin + read();
    const lengthBytes = at - lengthAt;
    const handlers = read();
    assert.equal(handlers, 1);
    assert.equal(read(), 0);  // Catch-all.
    const handler = read();
    read();  // Handler byte length, or zero when unspecified.
    regions.push({begin, end, handler, lengthAt, lengthBytes});
  }
  const boundaries = [...code.matchAll(/# offset: (0x[0-9a-f]+), \[/g)]
    .map(([, offset]) => Number(offset) - instructions);
  return {instructions, boundaries, regions};
}

function encodeUleb(value) {
  const bytes = [];
  while (value >= 128) {
    bytes.push((value & 127) | 128);
    value >>>= 7;
  }
  return [...bytes, value];
}

function cut(bytes, region, end) {
  const length = encodeUleb(end - region.begin);
  assert.equal(length.length, region.lengthBytes);
  bytes.set(length, region.lengthAt);
}

function updateChecksum(bytes) {
  const modulus = 65521;
  const checksum = 8, checksumEnd = 12;
  let low = 1, high = 0;
  for (const byte of bytes.subarray(checksumEnd)) {
    low = (low + byte) % modulus;
    high = (high + low) % modulus;
  }
  bytes.writeUInt32LE(high * 65536 + low, checksum);
}

function crossing(bytes, assembly, variant) {
  const {instructions, boundaries, regions} = catchTable(bytes, assembly);
  const [inner, relay, masked] = regions;
  assert.ok(relay.begin < inner.begin && inner.end <= relay.end);
  const ends = boundaries.filter(pc => inner.begin < pc && pc < inner.end &&
      encodeUleb(pc - relay.begin).length === relay.lengthBytes);
  assert.ok(ends.length);
  cut(bytes, relay, ends[Math.floor(ends.length / 2)]);
  if (variant === 'masked-handler') {
    // The user handler covers the original throwing instructions. Its end
    // precedes the separate forwarding handler that rethrows to the caller.
    assert.ok(masked.begin <= relay.begin && masked.end > relay.handler);
    cut(bytes, masked, inner.end);
  } else if (variant === 'observable-cleanup') {
    // For the synchronous O2 fixture, replacing poplexenv with return keeps
    // the encoded size but makes the handler return the exception as a value.
    const pop = boundaries.find(pc => pc >= relay.handler && bytes[instructions + pc] === 0x69);
    assert.ok(pop !== undefined && pop < relay.handler + 4);
    bytes[instructions + pop] = 0x64;
  }
  updateChecksum(bytes);
}

async function observe(run, limit, cutoff, fault) {
  const events = [], escaped = [];
  const incoming = {get retry() { events.push(['retry']); return false; }};
  const replacement = {};
  const describe = error => error === incoming ? 'incoming' :
    error === replacement ? 'replacement' : error?.name;
  const register = closure => {
    escaped.push(closure);
    events.push(['register', closure()]);
    if (fault === 'register' && escaped.length === 1) throw incoming;
  };
  const fetch = (step, before) => {
    events.push(['fetch', before, step]);
    if (before === 0) {
      if (['fetch', 'handler', 'handler-reject'].includes(fault)) throw incoming;
      if (fault === 'rejection') return Promise.reject(incoming);
      if (fault === 'value') return {get length() { throw incoming; }};
    }
    return before >= cutoff ? [] : [before + 1, step];
  };
  const onError = (error, step) => {
    events.push(['handler', describe(error), step]);
    if (fault === 'handler') throw replacement;
    if (fault === 'handler-reject') return Promise.reject(replacement);
  };
  const store = (before, step) => {
    events.push(['store', before, step]);
    if (fault === 'store') throw replacement;
  };
  try {
    const result = await run(limit, register, fetch, onError, store);
    events.push(['return', result === incoming ? 'incoming' : result]);
  }
  catch (error) { events.push(['escaped', describe(error)]); }
  events.push(['closures', escaped.map(closure => closure())]);
  return events;
}

try {
  let comparisons = 0, protectedRejections = 0;
  for (const [variant, asynchronous, completion, levels, defaultLimit] of [
    ['break-sync', false, 'break', [0, 1, 2]],
    ['break-async', true, 'break', [0, 1, 2]],
    ['break-async-default', true, 'break', [0, 1, 2], true],
    ['continue-async', true, 'continue', [0, 1, 2]],
    ['return-async', true, 'return output', [0, 1, 2]],
    ['masked-handler', true, 'break', [1, 2]],
    ['observable-cleanup', false, 'break', [1, 2]],
  ]) {
    const masked = variant === 'masked-handler';
    const text = body(asynchronous, completion, masked, defaultLimit);
    // The shortened relay protects registration. Inner throws dispatch
    // to the inner handler first, and store lies beyond the shortened end.
    const oracle = variant === 'observable-cleanup'
      ? body(asynchronous, completion, masked, defaultLimit, true) : text;
    const expected = (await import('data:text/javascript;base64,' + Buffer.from(oracle).toString('base64'))).run;
    const source = join(directory, variant + '.js');
    writeFileSync(source, text);
    for (const level of levels) {
      const base = join(directory, `${variant}-O${level}`);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js',
        '--target-api-version=24', `--opt-level=${level}`, `--output=${base}.abc`, source]);
      execFileSync(disassembler, ['--verbose', base + '.abc', base + '.pa']);
      const bytes = readFileSync(base + '.abc');
      crossing(bytes, readFileSync(base + '.pa', 'utf8'), variant);
      writeFileSync(base + '.crossing.abc', bytes);
      execFileSync(engine, [base + '.crossing.abc', base, '--workers', '8', '--debug-artifacts']);
      const [record] = JSON.parse(readFileSync(join(base, 'manifest.json'))).records.filter(row => row.source_status !== 2);
      if (masked) {
        // The masked case reaches binding verification on this profile.
        // An unproved binding must still prevent publication.
        assert.equal(record.source_status, 3, variant);
        assert.deepEqual(record.source_failure.causes.at(-1),
          {domain: 'abcd::source::TreeObligation', value: 11}, variant);
        ++protectedRejections;
        continue;
      }
      assert.equal(record?.source_complete, true, base + ' ' + JSON.stringify(record?.source_failure));
      const actual = (await import(pathToFileURL(join(base, record.source)))).run;
      const faults = ['none', 'register', 'fetch', 'handler', 'value', 'store'];
      if (asynchronous) faults.push('rejection', 'handler-reject');
      const limits = defaultLimit ? [undefined, 0, 2, 5] : [0, 2, 5];
      for (const argument of limits) for (const cutoff of [0, 2, 5]) for (const fault of faults) {
        // Continuing on an empty page requires another iteration but no
        // cursor change. That loop is intentionally unbounded in the input.
        if (completion === 'continue' && cutoff < argument) continue;
        assert.deepEqual(await observe(actual, argument, cutoff, fault),
          await observe(expected, argument, cutoff, fault), `${variant}/${level}/${argument}/${cutoff}/${fault}`);
        ++comparisons;
      }
    }
  }
  console.log(JSON.stringify({comparisons, protectedRejections}));
} finally {
  rmSync(directory, {recursive: true, force: true});
}
