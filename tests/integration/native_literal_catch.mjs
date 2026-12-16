// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {parseJavaScript} from './class_reference.mjs';

const [structure, fixtures] = process.argv.slice(2);
const temporary = mkdtempSync(join(tmpdir(), 'abcd-native-literal-catch-'));
const instantiate = async source =>
  (await import('data:text/javascript;base64,' + Buffer.from(source).toString('base64'))).createFilesDir;
const descriptor = Object.getOwnPropertyDescriptor(Array.prototype, 'forEach');

function observe(createFilesDir, fault) {
  const events = [];
  const error = {toJSON() {
    events.push(['serialize', this === error]);
    if (fault === 'serializer') throw error;
    return 'original error';
  }};
  let coercions = 0;
  const directory = {[Symbol.toPrimitive]() {
    events.push(['coerce directory', ++coercions, this === directory]);
    if (fault === `directory ${coercions}`) throw error;
    return 'group';
  }};
  const file = {replace(pattern, replacement) {
    events.push(['normalize', this === file, pattern instanceof RegExp, pattern.flags, replacement]);
    if (fault === 'file') throw error;
    return 'name';
  }};
  const segments = {
    get length() { events.push(['length']); return 2; },
    get 0() { events.push(['directory']); return directory; },
    get 1() { events.push(['file']); return file; }
  };
  const path = {
    split(separator) {
      events.push(['split', this === path, separator]);
      if (fault === 'split') throw error;
      return segments;
    },
    [Symbol.toPrimitive]() {
      events.push(['coerce path', this === path]);
      if (fault === 'path') throw error;
      return '/group/name';
    }
  };
  let receiver;
  Object.defineProperty(Array.prototype, 'forEach', {
    configurable: true,
    get() {
      receiver = this;
      events.push(['get forEach']);
      if (fault === 'getter') throw error;
      if (fault === 'noncallable') return null;
      return function(callback) {
        events.push(['invoke forEach', this === receiver, Object.getPrototypeOf(this) === Array.prototype,
          Object.getOwnPropertyDescriptors(this)]);
        if (fault === 'invoke' || fault === 'serializer' || fault === 'report') throw error;
        return Reflect.apply(descriptor.value, this, [callback]);
      };
    }
  });
  try {
    let calls = 0;
    const result = createFilesDir(function(value) {
      events.push(['consume', ++calls, this === undefined, value]);
      if (fault === `callback ${calls}`) throw error;
    }, function(message) {
      events.push(['report', this === undefined, message]);
      if (fault === 'report') throw error;
    }, path);
    return {events, fileIdentity: result.file === file, normalized: result.normalized};
  } catch (caught) {
    return {events, originalError: caught === error};
  } finally {
    Object.defineProperty(Array.prototype, 'forEach', descriptor);
  }
}

try {
  const oracle = await instantiate(readFileSync(join(fixtures, 'literal_catch.js'), 'utf8'));
  const scenarios = ['normal', 'split', 'file', 'path', 'directory 1', 'directory 2', 'getter',
    'noncallable', 'invoke', 'callback 1', 'callback 2', 'callback 3', 'report', 'serializer'];
  for (const level of [0, 1, 2]) {
    const output = join(temporary, `O${level}`);
    execFileSync(structure, [join(fixtures, `literal_catch-O${level}.abc`), output, '--value-source']);
    const {records} = JSON.parse(readFileSync(join(output, 'manifest.json')));
    const record = records.find(row => row.planned_source === 'sources/literal_catch.mjs');
    assert.equal(record.source_complete, true, JSON.stringify(record.source_failure));
    const source = readFileSync(join(output, record.source), 'utf8');
    const decompiled = await instantiate(source);
    for (const fault of scenarios) assert.deepEqual(observe(decompiled, fault), observe(oracle, fault), fault);

    // Force the original scope defect in valid JS. A coercion failure would
    // now run the protected call's catch instead of escaping to the caller.
    const [declaration] = parseJavaScript(source).body;
    const body = declaration.declarations[0].init.body.body;
    const literal = body.find(node => node.type === 'VariableDeclaration' &&
      node.declarations[0].init?.type === 'ArrayExpression');
    const protectedCall = body.find(node => node.type === 'TryStatement');
    assert.ok(literal && protectedCall && literal.end < protectedCall.start);
    const moved = source.slice(0, literal.start) + source.slice(literal.end, protectedCall.block.start + 1) +
      source.slice(literal.start, literal.end) + source.slice(protectedCall.block.start + 1);
    const mutated = await instantiate(moved);
    for (const fault of ['directory 1', 'directory 2'])
      assert.notDeepEqual(observe(mutated, fault), observe(oracle, fault), fault);
  }
  console.log('O0/O2: 28 behavior comparisons and four changed-catch observations passed');
} finally {
  rmSync(temporary, {recursive: true, force: true});
}
