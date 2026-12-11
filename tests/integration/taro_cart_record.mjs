import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const [engine, sample] = process.argv.slice(2);
const work = mkdtempSync(join(process.cwd(), 'abcd-taro-cart-'));

function original(api, logger) {
  api.triggerJDRoute({
    name: 'resetPageParams',
    args: [api.getCurrentInstance()?.page?.params],
    complete(reply) { logger.log('重置参数', reply); },
  });
}

function observe(run, input, fault, replace) {
  const events = [];
  const failure = {};
  const record = (name, value) => {
    events.push(name);
    if (name === fault) throw failure;
    return value;
  };
  const page = {get params() { return record('get params', 29); }};
  const instance = {get page() {
    return record('get page', input === 'page-null' ? null : input === 'page-undefined' ? undefined : page);
  }};
  const api = {
    get triggerJDRoute() {
      return record('get route', function (options) {
        assert.equal(this, api);
        const {name, args, complete} = options;
        assert.equal(name, 'resetPageParams');
        assert.deepEqual(args, [input === 'present' ? 29 : undefined]);
        assert.equal(Object.hasOwn(args, 0), true);
        record('invoke route');
        complete(17);
      });
    },
    get getCurrentInstance() {
      return record('get instance', function () {
        assert.equal(this, api);
        if (replace) Object.defineProperty(api, 'triggerJDRoute', {value() { assert.fail('late member lookup'); }});
        return record('call instance', input === 'instance-null' ? null : input === 'instance-undefined' ? undefined : instance);
      });
    },
  };
  const logger = {log(label, value) {
    assert.equal(this, logger);
    assert.deepEqual([label, value], ['重置参数', 17]);
    record('callback');
  }};
  try { run(api, logger); }
  catch (error) { assert.equal(error, failure); return {events, threw: true}; }
  return {events, threw: false};
}

try {
  const selection = join(work, 'entities.txt');
  const output = join(work, 'export');
  writeFileSync(selection, '3825896\n');
  execFileSync(engine, [sample, output, '--workers', '8', '--debug-artifacts', '--entities', selection]);
  const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
  assert.equal(manifest.sha256, 'f7e531cc2f77511c7d349873b8bf38a47726c4964585f6fe8ebcd878cad50025');
  const [record] = manifest.records;
  assert.equal(record.entity, 3825896);
  assert.equal(record.source_complete, true, JSON.stringify(record.source_failure));
  const path = join(output, record.source);
  execFileSync(process.execPath, ['--check', path]);
  const {positions} = JSON.parse(readFileSync(join(output, record.method_positions), 'utf8'));
  const invocation = positions.filter(p => p.method === 3865394 && p.pc === 132 && p.origin_kind === 'instruction');
  assert.equal(invocation.length, 1);
  const expression = readFileSync(path).subarray(invocation[0].begin[0], invocation[0].end[0]).toString('utf8');
  // The source map identifies the original invocation. Supply only its local
  // snapshot bindings and the two external dependencies for the comparison.
  const locals = [...new Set(expression.match(/\b(?:result|value|local)\d+\b/g))];
  const recovered = new Function('Taro__default', 'console', '"use strict";\n' +
    locals.map(name => `let ${name};`).join('\n') + `\n${expression};`);
  let comparisons = 0;
  for (const input of ['instance-null', 'instance-undefined', 'page-null', 'page-undefined', 'present']) {
    for (const replace of [false, true]) {
      for (const fault of [undefined, ...observe(original, input, undefined, replace).events]) {
        assert.deepEqual(observe(recovered, input, fault, replace), observe(original, input, fault, replace));
        ++comparisons;
      }
    }
  }
  console.log(`Cart record, source map and ${comparisons} behavioral comparisons`);
} finally {
  rmSync(work, {recursive: true, force: true});
}
