// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

// Member-call references across an argument's selection region
// (docs/design/source-recovery/call-references.md). The callee read stays one
// native `o.f(...)` whose reference is evaluated before the arguments; each
// admitted fixture is executed against its original source under a logging
// harness (getters, receiver, rewrite, throw, non-callable). Mutations that
// detach the receiver or re-read the getter must change the trace.
//
// usage: node call_references.mjs ABC_STRUCTURE FIXTURE_DIR
import assert from 'node:assert/strict';
import {spawnSync} from 'node:child_process';
import {copyFileSync, mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';

const [structure, fixtures] = process.argv.slice(2);
// The ph* fixtures put the call inside try/catch, so they take the phased
// (exception-aware) route; their callee and argument chains start at globalThis.
const complete = ['single', 'twoargs', 'computed', 'rewrite', 'throwing', 'noncallable',
  'phplain', 'phtrue', 'phfalse', 'phthrow', 'phrewrite', 'phnoncall', 'realmlit',
  // Composed across committed selections (call-references.md §5.4).
  'phconcat', 'phtwo', 'phsiblings', 'phprim', 'phprimthrow', 'phrewritearm', 'phassign', 'phthrowarm', 'phorphan', 'phnested',
  'phcomma',
  // A nested `??` selection whose constant fallback is shared (shared_fallbacks).
  'optarg', 'phireceiver-o0', 'phireceiver-o2'];
const throwsBeforeCall = new Set(['throwing', 'phthrow', 'phprimthrow', 'phthrowarm']);
const directory = mkdtempSync(join(tmpdir(), 'abcd-call-references-'));
try {
  const exportRecord = name => {
    const output = join(directory, 'out', name);
    const run = spawnSync(structure, [join(fixtures, name + '.abc'), output, '--workers', '8', '--debug-artifacts'],
      {encoding: 'utf8'});
    assert.equal(run.status, 0, run.stderr);
    const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
    const records = manifest.records.filter(record => record.source_status !== 2);
    assert.equal(records.length, 1, name);
    return {output, record: records[0]};
  };
  const evaluate = (file, mode) => {
    const args = [join(fixtures, 'harness.mjs'), file];
    if (mode) args.push(mode);
    const run = spawnSync(process.execPath, args, {encoding: 'utf8'});
    assert.equal(run.status, 0, run.stderr);
    return run.stdout.trim();
  };
  const optimized = [...new Set(complete.map(name => name.replace(/-o[02]$/, '')))];
  function checkInputs(level, inputs) {
    const mutations = {detach: 0, reread: 0};
    for (const name of inputs) {
      const {output, record} = exportRecord(join(level, name));
      assert.equal(record.source_status, 0, name + ' ' + JSON.stringify(record));
      const original = join(directory, name + '.orig.mjs');
      copyFileSync(join(fixtures, name.replace(/-o[02]$/, '') + '.js'), original);
      const decompiled = join(output, record.source);
      const expected = evaluate(original);
      assert.equal(evaluate(decompiled), expected, name);
      if (name === 'phcomma') {
        for (const mode of ['lookup-throw', 'argument-throw', 'rewrite', 'replace-receiver',
          'predicate-false', 'predicate-throw', 'arm-throw']) {
          assert.equal(evaluate(decompiled, mode), evaluate(original, mode), mode);
        }
      }
      const text = readFileSync(decompiled, 'utf8');
      for (const [kind, replace] of [
          ['detach', member => `(0, ${member})(`],
          ['reread', member => `(${member}, ${member.replace(/\.f$/, '')}).f(`]]) {
        // The receiver is unobservable when the argument throws before the call.
        if (!text.includes('globalThis.obj.f(') || (kind === 'detach' && throwsBeforeCall.has(name))) continue;
        const mutated = join(directory, `${name}.${kind}.mjs`);
        writeFileSync(mutated, text.replace('globalThis.obj.f(', replace('globalThis.obj.f')));
        assert.notEqual(evaluate(mutated), expected, `${name} ${kind} mutation must be detected`);
        ++mutations[kind];
      }
    }
    assert.ok(mutations.detach > 0 && mutations.reread > 0, JSON.stringify(mutations));
    console.log(level || 'baseline', inputs.length, mutations);
  }
  checkInputs('', complete);
  checkInputs('O1', optimized);
} finally {
  rmSync(directory, {recursive: true, force: true});
}
