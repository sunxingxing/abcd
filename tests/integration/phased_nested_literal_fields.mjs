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
      execFileSync(engine, [abc, output, '--debug-artifacts']);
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

async function checkSeparateFieldSaves(directory) {
  const source = `import lazy { binding } from './binding.mjs';
    import { service } from './service.mjs';
    export class Runner {
      static async run(input) {
        let connection = null;
        let row = input.data;
        try {
          const packet = { p: store.get(binding.v) ?? 0, nested: { row: row.v?.a ?? 1, final: row.last } };
          connection = service.open();
          const answer = await connection.run(JSON.stringify(packet));
          return answer?.result ?? 0;
        } catch (error) {
          input.log(error);
          return { checkpoint: undefined, error };
        } finally {
          input.finished(undefined);
          connection?.close();
        }
      }
    }`;
  const load = text => new Function('binding', 'service', 'store',
    text.replace(/^\s*import [^\n]+$/gm, '')
      .replace('export class Runner', 'class Runner')
      .replace(/^export \{ Runner as Runner \};$/m, '') + '\nreturn Runner;');
  const original = load(source);
  const observe = async (make, failure) => {
    const events = [];
    const thrown = {};
    const mark = (name, value) => {
      events.push(name);
      if (name === failure) throw thrown;
      return value;
    };
    const connection = {
      async run(packet) {
        assert.equal(this, connection);
        assert.deepEqual(JSON.parse(packet), { p: 0, nested: { row: 7, final: 3 } });
        return mark('run', { get result() { return mark('result', 5); } });
      },
      close() { assert.equal(this, connection); mark('close'); },
    };
    const input = {
      get data() { return { v: { a: 7 }, get last() { return mark('last', 3); } }; },
      finished(value) { assert.equal(value, undefined); mark('finished'); },
      log(error) { assert.equal(error, thrown); mark('catch'); },
    };
    const result = await make({ v: 0 }, { open() { return mark('open', connection); } },
      { get() { return mark('get', null); } }).run(input);
    if (result?.error) {
      assert.equal(result.error, thrown);
      assert.equal(result.checkpoint, undefined);
      return { events, caught: true };
    }
    return { events, result };
  };
  const input = join(directory, 'separate-field-saves.ts');
  writeFileSync(input, source);
  let cases = 0;
  for (const level of [0, 2]) {
    const output = join(directory, 'separate-field-saves-O' + level);
    const abc = output + '.abc';
    execFileSync(compiler, ['--module', '--merge-abc', '--extension=ts', '--target-api-version=18',
      `--opt-level=${level}`, `--output=${abc}`, input]);
    execFileSync(engine, [abc, output, '--debug-artifacts']);
    const records = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8')).records;
    const record = records.find(record => record.source_status !== 2);
    assert.equal(record.source_status, 0, JSON.stringify({ level, record }));
    const actual = load(readFileSync(join(output, record.source), 'utf8'));
    for (const failure of [null, 'get', 'last', 'open', 'run', 'result']) {
      assert.deepEqual(await observe(actual, failure), await observe(original, failure));
      ++cases;
    }
  }
  return cases;
}

async function checkCompletedArguments(directory) {
  const handlers = [
    'return error.code;',
    `const code = String(error.result || error.code || "unknown");
     sink.trace(JSON.stringify({code, message: error.message ?? ""}));
     return code;`,
  ];
  const observe = async (run, failed, input, fault) => {
    const events = [];
    const failure = {code: 'thrown'};
    const mark = (name, value) => {
      events.push(name);
      if (events.length === fault) throw failure;
      return value;
    };
    const answer = {
      get error() { return mark('error', failed ? details : undefined); },
      get session() { return mark('session', 'session'); },
      get cookies() { return mark('cookies', input ? [input] : undefined); },
    };
    const details = {
      code: 'response',
      get result() { return mark('result', input ? 42 : undefined); },
      get status() { return mark('status', 17); },
      get extInfo() { return mark('info', {get url() { return mark('url', input); }}); },
      get message() { return mark('message', 'details'); },
      get reason() { return mark('reason', 'reason'); },
    };
    const service = {
      get load() { return mark('load getter', async function () {
        assert.equal(this, service);
        return mark('load', answer);
      }); },
      get update() { return mark('update getter', async function (session, cookies) {
        assert.equal(this, service);
        assert.equal(session, 'session');
        assert.deepEqual(cookies, input ? [input] : []);
        return mark('update', input !== 'false');
      }); },
      get user() { return mark('user getter', function () {
        assert.equal(this, service);
        return mark('user', input ? 6 : null);
      }); },
    };
    function sink(...args) { mark(['sink', args]); }
    Object.defineProperty(sink, 'trace', { get() { return mark('trace getter', function (payload) {
      assert.equal(this, sink);
      mark(['trace', JSON.parse(payload)]);
    }); } });
    const callback = code => mark(['callback', code], input !== 'false');
    try { return { events, value: await run(service, sink, callback) }; }
    catch (error) { assert.equal(error, failure); return { events, thrown: true }; }
  };
  const load = async source => (await import('data:text/javascript;base64,' + Buffer.from(source).toString('base64'))).run;
  let cases = 0;
  for (const [index, handler] of handlers.entries()) {
    const source = `export async function run(service, sink, callback) {
      try {
        const answer = await service.load();
        if (answer.error) {
          const code = String(answer.error.result || answer.error.status);
          if (callback && callback(code)) {
            const url = Object.keys(answer.error.extInfo).includes("url") && answer.error.extInfo.url || undefined;
            sink(url && url.length > 0 ? url : "base", code, answer.error.message, answer.error.reason);
          }
          throw answer.error;
        }
        const id = await service.update(answer.session, answer.cookies ?? []);
        sink.trace(JSON.stringify({status: id ? "success" : "fail", id: service.user() ?? -1}));
        return "ok";
      } catch (error) { ${handler} }
    }`;
    const original = await load(source);
    const input = join(directory, `completed-arguments-${index}.js`);
    writeFileSync(input, source);
    for (const api of [13, 24]) for (const level of [0, 2]) {
      const output = join(directory, `completed-arguments-${index}-${api}-O${level}`);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', `--target-api-version=${api}`,
        `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--debug-artifacts']);
      const records = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8')).records;
      const record = records.find(record => record.source_status !== 2);
      assert.equal(record.source_status, 0, JSON.stringify({ index, api, level, record }));
      const actual = await load(readFileSync(join(output, record.source), 'utf8'));
      for (const failed of [false, true]) for (const value of ['', 'true', 'false']) {
        const expected = await observe(original, failed, value, 0);
        for (let fault = 0; fault <= expected.events.length; ++fault) {
          assert.deepEqual(await observe(actual, failed, value, fault), await observe(original, failed, value, fault));
          ++cases;
        }
      }
    }
  }
  return cases;
}

function checkGuardedFieldSelections(directory) {
  const condition = 'split.enabled() ? mode.styles.PINNED : mode.styles.DEFAULT';
  const observe = (text, scenario) => {
    const { early, spacing, style, compact, fault } = scenario;
    const trace = [];
    const mark = (event, value) => {
      trace.push(event);
      if (event === fault) throw new Error('injected');
      return value;
    };
    const receiver = {
      get send() {
        return mark('send getter', function (fields) {
          assert.equal(this, receiver);
          mark(['send', fields]);
        });
      },
    };
    const owner = { getAction() { return mark('receiver', receiver); } };
    const input = {
      get message() {
        // Any callee read after the first field would invoke the wrong method.
        Object.defineProperty(receiver, 'send', { value() { assert.fail('callee was read again'); } });
        return mark('message', 'ready');
      },
      get timeout() { return mark('timeout', null); },
      get spacing() { return mark('spacing', spacing); },
      get style() { return mark('style', style); },
      get a() { return mark('fallback input', 3); },
    };
    const mode = { get styles() {
      return mark('styles', {
        get PINNED() { return mark('pinned', 5); },
        get DEFAULT() { return mark('default', 9); },
      });
    } };
    const split = { enabled() { return mark('split', compact); } };
    const logger = {
      warn(context, message) {
        assert.equal(context, 'delivery');
        assert.match(message, /^failed: /);
        const reason = message.includes('before initialization') ? 'TDZ' : message;
        mark(['catch', reason]);
      },
      fallback(fields) { mark(['fallback', fields.value]); },
    };
    let initialized = false;
    const init = deliver => {
      assert.equal(initialized, false);
      if (early) deliver(owner, input);
      initialized = true;
      return 80;
    };
    const load = new Function('mode', 'split', 'logger', 'cfg', 'init',
      text.replace(/^import [^\n]+$/gm, '')
        .replace('export const deliver', 'const deliver')
        .replace(/^export \{ deliver as "deliver" \};$/m, '') + '\nreturn deliver;');
    const deliver = load(mode, split, logger, {}, init);
    assert.equal(initialized, true);
    if (!early) deliver(owner, input);
    return trace;
  };
  let cases = 0;
  for (const [label, fallback, levels] of [
    ['checkedField', '7', [0, 2]],
    ['sharedFallback', condition, [2]],
  ]) {
    const source = `import mode from "./mode.mjs";
      import { split } from "./screen.mjs";
      import logger from "./log.mjs";
      import cfg, { init } from "./cfg.mjs";
      const helper = (input) => logger.fallback({value: input.a ?? K});
      export const deliver = (target, input) => {
        try {
          target.getAction().send({message: input.message, timeout: input.timeout ?? 1500,
            spacing: input.spacing ?? K, style: input.style ?? (${fallback})});
        } catch (error) {
          logger.warn("delivery", "failed: [" + error.message + "]");
          helper(input);
        }
      };
      const K = init(deliver);`.replace(/^ +(?=import)/gm, '');
    const input = join(directory, label + '.ts');
    writeFileSync(input, source);
    for (const level of levels) {
      const output = join(directory, `${label}-O${level}`);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=ts', '--target-api-version=24',
        `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--debug-artifacts']);
      const records = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8')).records;
      const record = records.find(record => record.source_status !== 2);
      assert.equal(record.source_status, 0, JSON.stringify({ label, level, record }));
      const actual = readFileSync(join(output, record.source), 'utf8');
      for (const early of [false, true]) for (const spacing of [null, 0])
        for (const style of [null, undefined, 0]) for (const compact of [false, true]) {
          const scenario = { early, spacing, style, compact };
          const original = observe(source, scenario);
          if (early && spacing === null) {
            assert.ok(original.some(item => Array.isArray(item) && item[0] === 'catch' && item[1] === 'TDZ'));
            assert.ok(!original.includes('style'));
          }
          if (style === 0) assert.ok(!original.includes('split'));
          assert.deepEqual(observe(actual, scenario), original);
          ++cases;
          for (const fault of original.filter(event => typeof event === 'string' && event !== 'fallback input')) {
            const injected = { ...scenario, fault };
            assert.deepEqual(observe(actual, injected), observe(source, injected));
            ++cases;
          }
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
      execFileSync(engine, [abc, output, '--debug-artifacts']);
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
  console.log(JSON.stringify({ cases, snapshotCases: await checkLiteralSnapshots(directory),
    separateSaveCases: await checkSeparateFieldSaves(directory),
    completedArgumentCases: await checkCompletedArguments(directory),
    guardedFieldCases: checkGuardedFieldSelections(directory) }));
} finally {
  rmSync(directory, { recursive: true, force: true });
}
