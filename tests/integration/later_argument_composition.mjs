import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {dirname, join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, compiler, directory] = process.argv.slice(2);
const root = mkdtempSync(join(directory, 'abcd-later-argument-'));
const dependency = 'export let constants; export function bind(value) { constants = value; }';
const variants = ['parameter', 'capture', 'module', 'computed', 'companion', 'constant'];

function fixture(name) {
  const member = name === 'computed' ? '[item.key]' : '.send';
  const left = name === 'constant' ? '"prefix"' : 'constants.tag';
  const call = `api${member}(item?.first, item?.second, ${left} + item?.third, item.final)`;
  const result = name === 'companion'
    ? `const reply = await ${call}; return await api.done(item?.first, reply);`
    : `return await ${call};`;
  const body = `
    try { ${result} }
    catch (error) { return audit(error); }
  `;
  if (name === 'capture')
    return `export function make(constants) { return async function run(api, item, audit) { ${body} } }`;
  if (name === 'module')
    return `import {constants} from './argument-input.mjs';
      export async function run(api, item, audit) { ${body} }`;
  return `export async function run(api, item, constants, audit) { ${body} }`;
}

async function load(file, name) {
  const importFile = path => import(pathToFileURL(path));
  if (name === 'module') {
    const input = join(dirname(file), 'argument-input.mjs');
    writeFileSync(input, dependency);
    const {bind} = await importFile(input);
    const {run} = await importFile(file);
    return (api, item, constants, audit) => {
      bind(constants);
      return run(api, item, audit);
    };
  }
  const {run, make} = await importFile(file);
  return name === 'capture' ? (api, item, constants, audit) => make(constants)(api, item, audit) : run;
}

async function observe(run, input, fault) {
  const trace = [];
  const marker = new Error('original');
  const step = (name, result) => {
    trace.push(name);
    if (name === fault) throw marker;
    return result;
  };
  const api = {};
  Object.defineProperty(api, 'send', {
    configurable: true,
    get() {
      return step('callee', function (...args) {
        assert.equal(this, api);
        step('call');
        return {then(resolve, reject) {
          trace.push('await');
          if (fault === 'reject') reject(marker);
          else resolve(args);
        }};
      });
    },
  });
  api.done = function (value, reply) {
    assert.equal(this, api);
    return step('done', [value, reply]);
  };
  const item = input === 'null' ? null : {
    get key() { return step('key', 'send'); },
    get first() { return step('first', 1); },
    get second() { return step('second', 2); },
    get third() { return step('third', input === 'number' ? 3 : 'third'); },
    get final() { return step('final', 4); },
  };
  const constants = {
    get tag() {
      if (fault === 'replace')
        Object.defineProperty(api, 'send', {value: () => step('replacement')});
      return step('left', {[Symbol.toPrimitive]() { return step('convert', 5); }});
    },
  };
  const audit = error => {
    assert.ok(error === marker || error instanceof TypeError);
    return step('catch', error === marker ? 'original' : error.name);
  };
  return {trace, value: await run(api, item, constants, audit)};
}

let comparisons = 0;
try {
  for (const name of variants) {
    const input = join(root, name + '.mjs');
    writeFileSync(input, fixture(name));
    const original = await load(input, name);
    for (const level of [0, 2]) {
      const label = `${name}-O${level}`;
      const abc = join(root, label + '.abc');
      const output = join(root, label);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=13',
        `--opt-level=${level}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--debug-artifacts', '--workers', '8']);
      const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const records = manifest.records.filter(record => record.source_status !== 2);
      assert.equal(records.length, 1, label);
      const [record] = records;
      assert.equal(record.source_complete, true, `${label}: ${JSON.stringify(record.source_failure)}`);
      const recovered = await load(join(output, record.source), name);
      for (const input of ['null', 'number', 'string']) {
        for (const fault of [undefined, 'key', 'callee', 'first', 'second', 'left', 'third', 'convert', 'final',
          'call', 'reject', 'done', 'replace']) {
          assert.deepEqual(await observe(recovered, input, fault), await observe(original, input, fault),
            `${label} ${input} ${fault}`);
          comparisons++;
        }
      }
    }
  }
} finally {
  rmSync(root, {recursive: true, force: true});
}
console.log(JSON.stringify({comparisons}));
