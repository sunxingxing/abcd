// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const [engine, compiler, build] = process.argv.slice(2);
const directory = mkdtempSync(join(build, 'abcd-phased-nested-literal-interval-'));
const field = 'cfg.resources.format({id: 17, params: []}.id, "" + cfg.type() + ":" + ' +
  '(cfg.primary?.title || cfg.secondary?.title) + "")';
const brand = `{icon: {id: 11, params: []}, name: cfg.resources.text({id: 9, params: []}.id),
  description: ${field}, qr: await cfg.qr()}`;
const fixtures = {
  field: `return await cfg.send({brand: ${brand}});`,
  nested: `return cfg.submit({first: cfg.first(), card: cfg.card.big({brand: ${brand},
    background: {opacity: false}}), last: cfg.last()});`,
  direct: 'return cfg.resources.format({id: 17, params: []}.id, cfg.primary?.title || cfg.secondary?.title);',
};

async function observe(run, primary, fault) {
  const events = [];
  const failure = {};
  const event = (name, result) => {
    events.push(name);
    if (name === fault) throw failure;
    return result;
  };
  const title = value => ({get title() { return event(`title ${value}`, value); }});
  let replacement = false;
  const resources = {
    get text() {
      return event('look up text', function (id) {
        assert.equal(this, resources);
        return event('text', `item ${id}`);
      });
    },
    get format() {
      const name = replacement ? 'replacement' : 'format';
      return event('look up format', function (id, label) {
        assert.equal(this, resources);
        return event(name, {id, label});
      });
    },
  };
  const card = {big(value) { assert.equal(this, card); return event('big', value); }};
  const cfg = {
    card,
    get resources() { return event('resources', resources); },
    get primary() {
      replacement = true;
      return event('primary', primary === null ? null : title(primary));
    },
    get secondary() { return event('secondary', title('fallback')); },
    type() { assert.equal(this, cfg); replacement = true; return event('type', 'image'); },
    async qr() { assert.equal(this, cfg); event('qr'); await Promise.resolve(); return event('resume', 'code'); },
    send(value) { assert.equal(this, cfg); return event('send', value); },
    first() { return event('first', 1); },
    last() { return event('last', 2); },
    submit(value) { assert.equal(this, cfg); return event('submit', value); },
  };
  try {
    const result = await run(cfg);
    return {events, result: JSON.stringify(result)};
  } catch (error) {
    assert.equal(error, failure);
    return {events, thrown: true};
  }
}

const load = async text => (await import(`data:text/javascript,${encodeURIComponent(text)}`)).run;

async function checkCrossRegionFieldImmediate() {
  const fields = `{items: spec.items instanceof Array ?
    {top: Number(spec.items[0]), right: Number(spec.items[1]),
     bottom: Number(spec.items[2]), left: Number(spec.items[3])} :
    Number(spec.items || 16), skew: base.getX(), rotate: base.getY(), animate: true}`;
  const observe = (run, kind, fail) => {
    const events = [];
    const fault = new Error('fixture');
    const mark = (name, result) => {
      events.push(name);
      if (events.length === fail) throw fault;
      return result;
    };
    const raw = number => ({valueOf() { return mark(`coerce ${number}`, number); }});
    const items = kind === 'list' ? [raw(5), raw(6), raw(7), raw(8)] : kind === 'scalar' ? raw(23) : 0;
    const arg = {};
    let result;
    const receiver = {
      make() { assert.equal(this, receiver); return mark('base', receiver); },
      get update() {
        return mark('lookup', function(first, options) {
          assert.equal(this, receiver);
          assert.equal(first, arg);
          mark('invoke');
          result = options;
        });
      },
      getX() { assert.equal(this, receiver); return mark('skew', 2); },
      getY() { assert.equal(this, receiver); return mark('rotate', 3); },
    };
    let replaced = false;
    const spec = {get items() {
      if (!replaced) {
        replaced = true;
        Object.defineProperty(receiver, 'update', {value() { assert.fail('repeated callee lookup'); }});
      }
      return mark('items', items);
    }};
    run(receiver, arg, spec, () => mark('done'), error => {
      assert.equal(error, fault);
      events.push('catch');
    });
    return {events, result};
  };
  let scenarios = 0;
  for (const [name, base] of [['parameter-base', 'receiver'], ['call-base', 'receiver.make()']]) {
    const source = `export function run(receiver, first, spec, done, error) {
      try {
        const base = ${base};
        base.update(first, ${fields});
        done();
      } catch (e) { error(e); }
    }`;
    const original = await load(source);
    const fixture = join(directory, `${name}.js`);
    writeFileSync(fixture, source);
    for (const level of [0, 1, 2]) {
      const out = join(directory, `${name}-O${level}`);
      const abc = `${out}.abc`;
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=24',
        `--opt-level=${level}`, `--output=${abc}`, fixture]);
      execFileSync(engine, [abc, out, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(out, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      assert.ok(record?.source_complete, `${out} ${JSON.stringify(record?.source_failure)}`);
      const actual = await load(readFileSync(join(out, record.source), 'utf8'));
      for (const kind of ['fallback', 'scalar', 'list']) {
        const {events, result} = observe(original, kind, 0);
        assert.equal(result.items instanceof Object ? result.items.top : result.items,
          kind === 'fallback' ? 16 : kind === 'scalar' ? 23 : 5);
        for (let fail = 0; fail <= events.length; ++fail) {
          assert.deepEqual(observe(actual, kind, fail), observe(original, kind, fail),
            `${name}/O${level}/${kind}/${fail}`);
          ++scenarios;
        }
      }
    }
  }
  console.log(`${scenarios} cross-region field scenarios`);
}

async function checkNestedPredicateOrder() {
  const predicates = {
    'field-read': 'gate.enabled && item?.kind === gate.target && item?.related?.length > min',
    'reversed-read': 'gate.enabled && gate.target === item?.kind && item?.related?.length > min',
  };
  const observe = (run, scenario, fail) => {
    const events = [];
    const failure = new Error('original operation');
    const mark = (name, value) => {
      events.push(name);
      if (events.length === fail) throw failure;
      return value;
    };
    const sink = {
      get report() {
        return mark('look up report', function(rows) {
          assert.equal(this, sink);
          return mark('report', rows[0]);
        });
      },
      fail(error) {
        assert.equal(this, sink);
        assert.equal(error, failure);
        events.push('catch');
        return null;
      },
    };
    const gate = {
      get enabled() { return mark('enabled', scenario !== 'disabled'); },
      get target() { return mark('target', 'active'); },
    };
    const min = {valueOf() { return mark('convert min', 3); }};
    const related = {get length() { return mark('length', scenario === 'short' ? 2 : 4); }};
    const item = scenario === 'null' ? null : {
      get title() {
        Object.defineProperty(sink, 'report', {value() { assert.fail('repeated report lookup'); }});
        return mark('title', 'product');
      },
      get kind() { return mark('kind', scenario === 'mismatch' ? 'inactive' : 'active'); },
      get related() { return mark('related', scenario === 'missing' ? null : related); },
      get label() { return mark('label', 'item'); },
    };
    return {events, result: run(sink, gate, item, min)};
  };
  let comparisons = 0;
  for (const [name, predicate] of Object.entries(predicates)) {
    const source = `export function run(sink, gate, item, min) {
      try {
        return sink.report([{a: item?.title ?? '', selected: (${predicate}) ? '1' : '0',
          b: item?.label || ''}]);
      } catch (error) { return sink.fail(error); }
    }`;
    const original = await load(source);
    const fixture = join(directory, `${name}.js`);
    writeFileSync(fixture, source);
    for (const level of [0, 1, 2]) {
      const out = join(directory, `${name}-O${level}`);
      const abc = `${out}.abc`;
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=18',
        `--opt-level=${level}`, `--output=${abc}`, fixture]);
      execFileSync(engine, [abc, out, '--workers', '8', '--debug-artifacts']);
      const {records} = JSON.parse(readFileSync(join(out, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      assert.ok(record?.source_complete, `${out} ${JSON.stringify(record?.source_failure)}`);
      const recovered = await load(readFileSync(join(out, record.source), 'utf8'));
      for (const scenario of ['disabled', 'null', 'mismatch', 'missing', 'short', 'matched']) {
        const {events, result} = observe(original, scenario, 0);
        assert.equal(result.selected, scenario === 'matched' ? '1' : '0');
        assert.equal(events.includes('related'), ['missing', 'short', 'matched'].includes(scenario));
        assert.equal(events.includes('length'), ['short', 'matched'].includes(scenario));
        for (let fail = 0; fail <= events.length; ++fail) {
          assert.deepEqual(observe(recovered, scenario, fail), observe(original, scenario, fail),
            `${name}/O${level}/${scenario}/${fail}`);
          ++comparisons;
        }
      }
    }
  }
  console.log(`${comparisons} nested predicate scenarios`);
}

function observeWrappedLiteral(run, present, failAt) {
  const events = [];
  const failure = {};
  const event = (name, value) => {
    events.push(name);
    if (events.length === failAt) throw failure;
    return value;
  };
  const token = {};
  const logger = {get info() {
    return event('lookup', function(tag, text) {
      assert.equal(this, logger);
      assert.equal(tag, token);
      return event('invoke', text);
    });
  }};
  const owner = {
    get abilityInfo() {
      Object.defineProperty(logger, 'info', {value() { return event('late lookup'); }});
      return event('ability', present ? {get device() { return event('device', 'cast'); }} : null);
    },
    get id() { return event('accessor', 31); },
    capture(error) {
      assert.equal(this, owner);
      events.push(error === failure ? 'caught fixture fault' : error.name);
      return 'caught';
    },
  };
  const convert = value => event('convert', value ?? 'absent');
  const key = Symbol.toPrimitive;
  // Observe the literal at the exact addition boundary, including key order
  // and the getter body, without using the decompiler to build the oracle.
  Object.defineProperty(Object.prototype, key, {configurable: true, value(hint) {
    assert.equal(hint, 'default');
    event('coerce');
    const fields = Object.keys(this);
    return JSON.stringify([fields, this.id, this.params]);
  }});
  try {
    return {result: run(logger, token, owner, convert), events};
  } finally {
    delete Object.prototype[key];
  }
}

async function checkWrappedLiteralArguments() {
  const variants = {
    array: '[convert(owner.abilityInfo?.device)]',
    object: '{id: 7, params: [convert(owner.abilityInfo?.device)]}',
    accessor: '{get id() { return owner.id; }, flag: true, params: [convert(owner.abilityInfo.device)]}',
    accessorCall: '{get id() { return owner.id; }, params: convert(owner.abilityInfo.device)}',
    accessorOptional: '{get id() { return owner.id; }, params: [owner.abilityInfo?.device]}',
  };
  const source = expression => `export function run(logger, tag, owner, convert) {
    try { ${expression} } catch (error) { return owner.capture(error); }
  }`;
  let scenarios = 0;
  for (const [name, literal] of Object.entries(variants)) {
    const text = source(`return logger.info(tag, "summary:" + ${literal});`);
    const original = await load(text);
    const reordered = await load(source(`const summary = "summary:" + ${literal}; return logger.info(tag, summary);`));
    assert.notDeepEqual(observeWrappedLiteral(original, true, 0), observeWrappedLiteral(reordered, true, 0));
    const input = join(directory, `wrapped-${name}.mjs`);
    writeFileSync(input, text);
    for (const level of [0, 1, 2]) {
      const out = join(directory, `wrapped-${name}-O${level}`);
      const abc = out + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--target-api-version=24',
        `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, out, '--debug-artifacts', '--workers', '8']);
      const {records} = JSON.parse(readFileSync(join(out, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      assert.ok(record?.source_complete, `${name}/O${level} ${JSON.stringify(record?.source_failure)}`);
      const recovered = await load(readFileSync(join(out, record.source), 'utf8'));
      for (const present of [true, false]) {
        const expected = observeWrappedLiteral(original, present, 0);
        assert.equal(expected.events[0], 'lookup');
        assert(expected.events.includes(present || literal.includes('?.') ? 'coerce' : 'TypeError'));
        for (let fault = 0; fault <= expected.events.length; ++fault) {
          assert.deepEqual(observeWrappedLiteral(recovered, present, fault),
            observeWrappedLiteral(original, present, fault), `${name}/O${level}/${present}/${fault}`);
          ++scenarios;
        }
      }
    }
  }
  console.log(`${scenarios} eager literal argument comparisons`);
}

try {
  for (const optimization of [1, 2]) for (const [name, body] of Object.entries(fixtures)) {
    const text = `export async function run(cfg) { ${body} }`;
    const before = await load(text);
    const source = join(directory, `${name}.mjs`);
    const output = join(directory, name + '-O' + optimization);
    const abc = `${output}.abc`;
    writeFileSync(source, text);
    execFileSync(compiler, ['--module', '--merge-abc', '--target-api-version=24', `--opt-level=${optimization}`,
      `--output=${abc}`, source]);
    execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
    const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
    const record = records.find(row => row.source_status !== 2);
    assert.ok(record?.source_complete, `${name} ${JSON.stringify(record?.source_failure)}`);
    const after = await load(readFileSync(join(output, record.source), 'utf8'));
    for (const primary of [null, '', 'chosen']) {
      for (const fault of ['', 'look up format', 'type', 'primary', 'secondary', 'format', 'qr', 'resume', 'big', 'last']) {
        assert.deepEqual(await observe(after, primary, fault), await observe(before, primary, fault),
          `${name}/${primary}/${fault}`);
      }
    }
  }
  await checkCrossRegionFieldImmediate();
  await checkNestedPredicateOrder();
  await checkWrappedLiteralArguments();
} finally {
  rmSync(directory, {recursive: true, force: true});
}
