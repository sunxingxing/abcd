// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const [engine, compiler, build] = process.argv.slice(2);
const directory = mkdtempSync(join(build, 'local-selection-reference-'));
const condition = 'kind !== blocked && !(a() || b() || c())';
const variants = [
  ['literal-plain', `return target.send({earlier: effect(), flag: ${condition}, cb: () => capture});`],
  ['callback-first-plain', `return target.send({earlier: effect(), cb: () => capture, flag: ${condition}});`],
  ['conditional-field-plain',
    'return target.send({earlier: effect(), flag: kind === blocked ? false : !(a() || b() || c()), cb: () => capture});'],
  ['same-tail-plain',
    `return target.send({earlier: effect(), flag: ${condition}, another: kind === blocked, cb: () => capture});`],
  ['unblocked-plain', 'return target.send({earlier: effect(), flag: !(a() || b() || c()), cb: () => capture});'],
  ['escaped-plain',
    `const choices={earlier: effect()}; save(choices); choices.flag=${condition}; choices.cb=()=>capture; return target.send(choices);`],
];
const sourceFor = body => `export function run(target, effect, kind, blocked, a, b, c, capture, save) { ${body} }`;
const load = async source =>
  (await import(`data:text/javascript;base64,${Buffer.from(source).toString('base64')}`)).run;

function observe(run, blocked, values, fail, replace) {
  const events = [], marker = {}, capture = {};
  let escaped;
  const signal = event => {
    events.push(event);
    if (event === fail) throw marker;
  };
  function invoke(label, options) {
    assert.equal(this, target);
    signal(label);
    if (escaped) assert.equal(options, escaped);
    assert.equal(options.cb(), capture);
    signal('callback');
    return {keys: Object.keys(options), flag: options.flag, earlier: options.earlier, another: options.another};
  }
  const target = {
    get send() {
      signal('get send');
      return function (options) { return invoke.call(this, 'original callee', options); };
    },
  };
  const effect = () => {
    signal('earlier field');
    if (replace) Object.defineProperty(target, 'send', {
      configurable: true,
      value(options) { return invoke.call(this, 'replacement callee', options); },
    });
    return 'first field';
  };
  const save = options => {
    signal('escaped object');
    escaped = options;
    let flag;
    Object.defineProperty(options, 'flag', {
      configurable: true, enumerable: true,
      set(value) { signal('flag setter'); flag = value; },
      get() { signal('flag getter'); return flag; },
    });
  };
  const inputs = values.map((value, i) => () => { signal(['a', 'b', 'c'][i]); return value; });
  try {
    const result = run(target, effect, blocked ? 1 : 0, 1, ...inputs, capture, save);
    return {events, result};
  } catch (error) {
    if (error !== marker) throw error;
    return {events, caught: true};
  }
}

try {
  for (const [name, body] of variants) {
    const source = sourceFor(body);
    const sourcePath = join(directory, `${name}.js`);
    writeFileSync(sourcePath, source);
    const original = await load(source);
    for (const opt of [0, 1, 2]) {
      const abc = join(directory, `${name}-O${opt}.abc`);
      const output = join(directory, `${name}-O${opt}`);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=24',
        `--record-name=${name}`, `--source-file=${name}.js`, `--opt-level=${opt}`, `--output=${abc}`, sourcePath]);
      execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      assert.equal(record.source_status, 0, `${name} O${opt} ${JSON.stringify(record.source_failure)}`);
      const recovered = await load(readFileSync(join(output, record.source), 'utf8'));
      for (const blocked of [false, true])
        for (const values of [[true, 0, 0], [0, 1, 0], [0, 0, {}], [0, 0, null]])
          for (const fault of ['', 'get send', 'earlier field', 'a', 'b', 'c', 'original callee', 'flag setter'])
            for (const replace of [false, true])
              assert.deepEqual(observe(recovered, blocked, values, fault, replace),
                observe(original, blocked, values, fault, replace),
                `${name} O${opt} ${JSON.stringify([blocked, values, fault, replace])}`);
    }
  }
} finally {
  rmSync(directory, {recursive: true, force: true});
}
