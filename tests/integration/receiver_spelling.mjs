// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const [engine, compiler] = process.argv.slice(2);
const dir = mkdtempSync(join(process.cwd(), 'receiver-spelling-'));
const load = text => import('data:text/javascript;base64,' + Buffer.from(text).toString('base64'));
const source = `
export class Panel extends Parent {
  constructor(options, offset = -1) {
    super(offset);
    this.level = options ? ("level" in options ? options.level : 9) : 9;
    this.flag = !options || !("flag" in options) ? false : options.flag;
    this.other = options ? ("other" in options ? options.other : 11) : 12;
    this.write = x => { this.level = x; };
  }
  change() { return value => () => { this.flag = value; }; }
  static update() { return value => { this.current = value; }; }
}
export class Delivery {
  run(f) {
    const launch = () => this;
    if (f) return f(launch);
    return launch();
  }
  later(f) {
    const defer = async () => this;
    return f ? f(defer) : defer();
  }
  conflict(f) {
    const taken = () => this.taken;
    return f ? f(taken) : taken();
  }
}
export class Dynamic {
  constructor() {
    const receiver = this;
    this.get = function () { return receiver; };
  }
}
export class Mutable {
  constructor() {
    let receiver = this;
    this.get = () => receiver;
    this.put = value => { receiver = value; };
  }
}
export class Keep extends Parent {
  constructor() {
    super();
    let saved = this;
    this.call = function () { return saved; };
    this.replace = value => { saved = value; };
  }
}`;
function observe({Panel, Keep, Dynamic, Mutable}, mode, replace) {
  const events = [];
  const alternate = {};
  const options = mode === 'absent' ? null : new Proxy({level: 0, flag: undefined}, {
    has(target, name) { events.push(['has', name]); return name in target; },
    get(target, name) {
      events.push(['get', name]);
      if (mode === 'throw') throw options;
      return target[name];
    }
  });
  globalThis.replacement = replace ? alternate : undefined;
  try {
    const panel = new Panel(options);
    events.push(panel === alternate, panel.offset, panel.level, panel.flag, panel.other);
    const stranger = {};
    panel.write.call(stranger, 8);
    Panel.prototype.change.call(panel)(true).call(stranger);
    Panel.update().call(stranger, 3);
    events.push(panel.level, panel.flag, Panel.current, Object.keys(stranger));
    globalThis.replacement = undefined;
    const dynamic = new Dynamic();
    assert.equal(dynamic.get.call(stranger), dynamic);
    const mutable = new Mutable();
    assert.equal(mutable.get(), mutable);
    mutable.put(stranger);
    assert.equal(mutable.get(), stranger);
    const keep = new Keep();
    assert.equal(keep.call.call(stranger), keep);
    keep.replace(stranger);
    assert.equal(keep.call(), stranger);
  } catch (error) {
    assert.equal(error, options);
    events.push('threw');
  }
  return events;
}
try {
  globalThis.Parent = class {
    constructor(offset) {
      const object = globalThis.replacement ?? this;
      object.offset = offset;
      return object;
    }
  };
  const original = await load(source);
  const input = join(dir, 'probe.js');
  writeFileSync(input, source);
  for (const level of [0, 2]) {
    const abc = join(dir, 'probe.abc');
    const out = join(dir, 'out-' + level);
    execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=18',
      '--opt-level=' + level, '--output=' + abc, input]);
    execFileSync(engine, [abc, out, '--workers', '8', '--debug-artifacts']);
    const record = JSON.parse(readFileSync(join(out, 'manifest.json'))).records.find(r => r.source_status !== 2);
    assert.equal(record.source_status, 0);
    const text = readFileSync(join(out, record.source), 'utf8');
    assert.match(text, /extends Parent \{/);
    assert.match(text, / = -1\)/);
    assert.match(text, /this\.level = .*&& .*\? .* : 9;/);
    assert.match(text, /this\.flag = .*&& /);
    assert.match(text, /this\.current = /);
    assert.match(text, /this\.flag = local\d+;/);
    const constructor = text.split('class Panel extends Parent {')[1].split('change()')[0];
    assert.doesNotMatch(constructor, /return local\d+;|local\d+ = this;/);
    assert.match(text, /const launch = \(\) =>/);
    assert.match(text, /const defer = async \(\) =>/);
    assert.doesNotMatch(text, /const taken =/);
    const recovered = await load(text);
    for (const mod of [original, recovered]) {
      const instance = new mod.Delivery();
      instance.taken = 31;
      for (const [method, name] of [['run', 'launch'], ['later', 'defer'], ['conflict', 'taken']]) {
        const callback = instance[method](fn => fn);
        assert.equal(callback.name, name);
        assert.equal(await callback.call({}), await instance[method]());
        assert.throws(() => new callback(), TypeError);
      }
    }
    for (const mode of ['absent', 'present', 'throw']) for (const replace of [true, false])
      assert.deepEqual(observe(recovered, mode, replace), observe(original, mode, replace));
  }
} finally {
  rmSync(dir, {recursive: true, force: true});
}
