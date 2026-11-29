import assert from 'node:assert/strict';
import { execFileSync } from 'node:child_process';
import { mkdtempSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { pathToFileURL } from 'node:url';

const [engine, compiler] = process.argv.slice(2);
const firstTrack = 'input.getTracker()?.(worker => worker.push(result))';
const inner = `{ onClick: () => input.ack(result), track: ${firstTrack} }`;
const argument = nested => `owner.send({
  result, action: ${nested}, track: input.getTracker()?.(worker => worker.push(input.ready)),
})`;
const variants = {
  afterAwait: `export async function run(owner, input) {
    const result = await input.ready;
    return ${argument(inner)};
  }`,
  caught: `export function run(owner, input) {
    const result = input.ready;
    try { return ${argument(inner)}; } catch (error) { return input.fail(error); }
  }`,
  observedChild: `export async function run(owner, input) {
    const result = await input.ready;
    const action = ${inner};
    input.expose(action);
    return ${argument('action')};
  }`,
  threeLevels: `export async function run(owner, input) {
    const result = await input.ready;
    return ${argument(`{ meta: { handler: ${inner}, label: input.label } }`)};
  }`,
  arrayChild: `export async function run(owner, input) {
    const result = await input.ready;
    return ${argument(`[${firstTrack}, input.label]`)};
  }`,
  arrayParent: `export async function run(owner, input) {
    const result = await input.ready;
    return ${argument(`[{ track: ${firstTrack}, label: input.label }]`)};
  }`,
};

async function observe(run, name, present, failing) {
  const events = [];
  const failure = {};
  const id = {};
  const mark = event => {
    events.push(event);
    if (events.length === failing) throw failure;
  };
  const worker = { push(value) {
    assert.equal(this, worker);
    assert.equal(value, id);
    mark('callback');
    return 'tracked';
  }};
  const invoke = function(params) {
    assert.equal(this, owner);
    assert.equal(params.result, id);
    mark('send');
    return params;
  };
  let readCallee = false;
  let exposed;
  const owner = { get send() { mark('callee'); readCallee = true; return invoke; } };
  let next = 0;
  const input = {
    get ready() { mark('ready'); return id; },
    get label() { mark('label'); return 'label'; },
    getTracker() {
      assert.equal(this, input);
      mark('tracker');
      if (readCallee) Object.defineProperty(owner, 'send', { value() { assert.fail('callee read again'); } });
      return present[next++] ? function(callback) {
        mark('track');
        return callback(worker);
      } : undefined;
    },
    expose(action) {
      assert.equal(this, input);
      mark('expose');
      assert.deepEqual(Object.keys(action), ['onClick', 'track']);
      exposed = action;
    },
    ack(value) { assert.equal(this, input); assert.equal(value, id); mark('click'); },
    fail(error) { assert.equal(this, input); assert.equal(error, failure); mark('catch'); return failure; },
  };
  try {
    const result = await run(owner, input);
    if (result === failure) return { events, completion: 'caught' };
    assert.equal(result.result, id);
    if (name === 'arrayChild' || name === 'arrayParent') {
      assert.ok(Array.isArray(result.action));
      return { events, completion: 'return', action: result.action, track: result.track };
    }
    const action = name === 'threeLevels' ? result.action.meta.handler : result.action;
    if (name === 'observedChild') assert.equal(action, exposed);
    action.onClick();
    return { events, completion: 'return', tracks: [action.track, result.track], fields: Object.keys(action) };
  } catch (error) {
    assert.equal(error, failure);
    return { events, completion: 'throw' };
  }
}

async function checkLiteralSnapshots(directory) {
  const dependency = join(directory, 'snapshot-dependency.mjs');
  writeFileSync(dependency, 'export let value; export function setValue(next) { value = next; }');
  const dependencyUrl = pathToFileURL(dependency).href;
  const { setValue } = await import(dependencyUrl);
  // Node supplies the live binding and getter effects. The emitted ArkTS
  // must independently retain the lazy import spelling when it was present.
  const load = async text => {
    const adapted = text.replace(/^import (?:lazy )?\{ value \} from ['"]\.\/snapshot-dependency\.mjs['"];$/m,
      `import { value } from ${JSON.stringify(dependencyUrl)};`);
    return (await import('data:text/javascript;base64,' + Buffer.from(adapted).toString('base64'))).read;
  };
  const observeSnapshot = async (read, failure) => {
    const events = [];
    const thrown = {};
    const event = (name, value) => {
      events.push(name);
      if (name === failure) throw thrown;
      return value;
    };
    const initial = {}, marker = {}, later = {};
    let reads = 0;
    setValue({ get inner() {
      const suffix = reads++ ? 'Again' : '';
      return event('read' + suffix, { get item() { return event('item' + suffix, 7); } });
    } });
    const input = {
      get initial() { return event('initial', initial); },
      async prepare() { return event('prepare'); },
      get marker() { return event('marker', marker); },
      get later() { return event('later', later); },
      get tail() { return event('tail', 42); },
    };
    const result = await read(input);
    if (result.error === undefined) return { result, events };
    assert.equal(result.error, thrown);
    const checkpoint = [initial, marker, later].indexOf(result.checkpoint);
    assert.notEqual(checkpoint, -1);
    return { checkpoint, events };
  };

  const variants = {
    arrayInObject: [true, '{flag: 1, values: [value.inner.item], tail: input.tail}'],
    objectInArray: [true, '[{flag: 1, item: value.inner.item}, input.tail]'],
    multipleReads: [true, '{values: [value.inner.item, value.inner.item], tail: input.tail}'],
    differentSnapshots: [true, '{flag: 1, values: [value.inner.item], tail: (checkpoint = input.later, input.tail)}'],
    eager: [false, '{flag: 1, item: value.inner.item, tail: input.tail}'],
  };
  let cases = 0;
  for (const [name, [lazy, literal]] of Object.entries(variants)) {
    const source = `import ${lazy ? 'lazy ' : ''}{ value } from './snapshot-dependency.mjs';
      export async function read(input) {
        let checkpoint = input.initial;
        try {
          await input.prepare();
          checkpoint = input.marker;
          return { result: ${literal} };
        } catch (error) {
          return { checkpoint, error };
        }
      }`;
    const input = join(directory, name + '.ts');
    writeFileSync(input, source);
    const original = await load(source);
    for (const level of [0, 2]) {
      const output = join(directory, name + '-O' + level);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=ts', '--target-api-version=18',
        `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--value-source']);
      const records = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8')).records;
      const record = records.find(record => record.source_status !== 2);
      assert.equal(record.source_status, 0, JSON.stringify({ name, level, failure: record.source_failure }));
      const text = readFileSync(join(output, record.source), 'utf8');
      assert.equal(text.includes('import lazy '), lazy);
      const actual = await load(text);
      const failures = [null, 'prepare', 'marker', 'read', 'item', 'tail'];
      if (name === 'differentSnapshots') failures.push('later');
      if (name === 'multipleReads') failures.push('readAgain', 'itemAgain');
      for (const fail of failures) {
        assert.deepEqual(await observeSnapshot(actual, fail), await observeSnapshot(original, fail));
        ++cases;
      }
    }
  }
  return cases;
}

const directory = mkdtempSync(join(tmpdir(), 'abcd-nested-literal-fields-'));
try {
  let cases = 0;
  for (const [name, source] of Object.entries(variants)) {
    const input = join(directory, name + '.js');
    writeFileSync(input, source);
    const original = (await import('data:text/javascript;base64,' + Buffer.from(source).toString('base64'))).run;
    for (const level of [0, 2]) {
      const output = join(directory, name + '-O' + level);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=18',
        `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--value-source']);
      const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = manifest.records.find(record => record.source_status !== 2);
      assert.equal(record.source_status, 0, JSON.stringify({ name, level, failure: record.source_failure }));
      const actual = (await import(pathToFileURL(join(output, record.source)))).run;
      for (const present of [[false, false], [true, true], [true, false], [false, true]]) {
        const expected = await observe(original, name, present, -1);
        assert.deepEqual(await observe(actual, name, present, -1), expected);
        ++cases;
        for (let fail = 1; fail <= expected.events.length; ++fail) {
          assert.deepEqual(await observe(actual, name, present, fail), await observe(original, name, present, fail));
          ++cases;
        }
      }
    }
  }
  console.log(JSON.stringify({ cases, snapshotCases: await checkLiteralSnapshots(directory) }));
} finally {
  rmSync(directory, { recursive: true, force: true });
}
