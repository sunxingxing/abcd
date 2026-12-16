// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const [engine, compiler] = process.argv.slice(2);
const dir = mkdtempSync(join(process.cwd(), 'receiver-spelling-'));
const load = text => import('data:text/javascript;base64,' + Buffer.from(text).toString('base64'));
const widths = [200, 201, 400];
const wide = widths.map(width => {
  const slots = Array.from({length: width}, (_, i) => i);
  return `export class Wide${width} {
    constructor(${slots.map(i => 'p' + i).join(', ')}) {
      ${slots.map(i => 'this.slot' + i + ' = p' + i + ';').join('\n')}
    }
  }`;
}).join('\n');
const source = `
${wide}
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
export class Range {
  constructor(a = Math.floor(5.5), b = 7, c = -7, d = [2, 3], e = false, f = 7) {
    this.start = a;
    this.high = b;
    this.low = c;
    this.steps = d;
    this.wrap = e;
    this.limit = f;
  }
}
export class Crate {
  constructor(seed = Math.floor(9.5), label, depth, items, rate) {
    let text;
    if (label !== undefined) text = label;
    else text = 4;
    const size = depth === undefined ? -2 : depth;
    const list = items === undefined ? [1, 3] : items;
    const factor = rate === undefined ? 4 : rate;
    this.id = seed;
    this.text = text;
    this.size = size;
    this.list = list;
    this.factor = factor;
  }
}
export class Raw {
  constructor(seed = 0, input) {
    const result = input === undefined ? 8 : input;
    this.seed = seed;
    this.value = result;
    this.raw = input;
  }
}
export class Slots {
  left = 0;
  right = 0;
  constructor(a = 1, b = 2) {
    this.left = 42;
    this.right = 43;
    this.left = a;
    this.right = b;
  }
}
export class Observed {
  left = 0;
  constructor(a, observe) {
    this.left = 44;
    observe(this);
    this.left = a;
  }
}
export class Setters {
  constructor(a) {
    this.count = 45;
    this.count = a;
  }
}
export class Collision {
  constructor(a, b) {
    this.Math = a;
    this.input = b;
    this.copy = b;
    this.rounded = Math.floor(a);
  }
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
  for (const level of [0, 1, 2]) {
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
    assert.match(text, /constructor\(start = Math.floor\(5.5\), high = 7, low = -7, steps = \[2, 3\], wrap = false, limit = 7\)/);
    assert.match(text, /constructor\(left = 1, right = 2\)/);
    assert.doesNotMatch(text, /this\.left = 42|this\.right = 43|constructor\(Math[,)]/);
    const recovered = await load(text);
    for (const args of [[], [null, null, 0, null, true], [undefined, 3, undefined, [9], false, 0]]) {
      for (const key of ['Range', 'Slots', 'Collision', 'Crate', 'Raw'])
        assert.deepEqual({...new recovered[key](...args)}, {...new original[key](...args)});
    }
    assert.match(text, /constructor\(id = Math.floor\(9.5\), text = 4, size = -2, list = \[1, 3\], factor = 4\)/);
    assert.equal(recovered.Crate.length, original.Crate.length);
    assert.notEqual(new recovered.Crate().list, new recovered.Crate().list);
    for (const width of widths) {
      const key = 'Wide' + width;
      const args = Array.from({length: width}, (_, i) => i * 3);
      assert.equal(recovered[key].length, width);
      assert.deepEqual({...new recovered[key](...args)}, {...new original[key](...args)});
      assert.ok(text.includes('this.slot' + (width - 1) + ' = slot' + (width - 1) + ';'));
    }
    assert.equal(recovered.Range.length, original.Range.length);
    assert.notEqual(new recovered.Range().steps, new recovered.Range().steps);
    for (const mod of [original, recovered]) {
      const events = [];
      Object.defineProperty(mod.Setters.prototype, 'count', {configurable: true, set(value) { events.push(value); }});
      new mod.Setters(9);
      const item = new mod.Observed(11, value => events.push(value.left));
      assert.deepEqual(events, [45, 9, 44]);
      assert.equal(item.left, 11);
    }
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
