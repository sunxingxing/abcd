import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {dirname, join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, compiler] = process.argv.slice(2);
const provider = 'export let receiver; export function install(value) { receiver = value; }';
const bodies = {
  conditional: 'const token = input.flag ? input.left() : input.right(); input.note(); return receiver.store(token ?? "");',
  constant: 'const token = input.flag ? 0 : input.right(); input.note(); return receiver.store(token ?? "");',
  optional: 'const token = input.get()?.value; input.note(); return receiver.store(token ?? "");',
  chain: 'const token = input.flag ? input.left() : input.right(); input.note(); return receiver.store(token ?? "").then(input.next);',
  switch: 'let token; switch(input.flag) { case 0: token = input.left(); break; default: token = input.right(); } input.note(); return receiver.store(token ?? "");',
  inside: 'return receiver.store((input.flag ? input.left() : input.right()) ?? "");',
};

function observe(load, install, flag, token, fault) {
  const events = [];
  const failure = new Error('sentinel');
  const at = (site, value) => {
    events.push(site);
    if (site === fault) throw failure;
    return value;
  };
  const input = {
    get flag() { return at('flag', flag); },
    left() { return at('left', token); },
    right() { return at('right', token); },
    get() { return at('get', token == null ? token : {get value() { return at('value', token); }}); },
    note() { at('note'); },
    get next() { return at('next', value => at('callback', value)); },
  };
  const receiver = {
    get store() {
      at('property');
      // Any evaluation of the input after the member read sees this update.
      // A value already saved at its own selection must keep its old value.
      const old = token;
      token = 'after property read';
      return function (argument) {
        assert.equal(this, receiver);
        const result = {argument, before: old};
        Object.defineProperty(result, 'then', {
          get() {
            return at('then', function (next) {
              assert.equal(this, result);
              return at('continued', next(argument));
            });
          },
        });
        return at('store', result);
      };
    },
  };
  install(receiver);
  const value = load(input, error => ['caught', error === failure]);
  return {value, events};
}

const root = mkdtempSync(join(tmpdir(), 'abcd-retained-phase-selection-'));
try {
  writeFileSync(join(root, 'receiver.mjs'), provider);
  const originalProvider = await import(pathToFileURL(join(root, 'receiver.mjs')));
  let compared = 0;
  for (const [name, body] of Object.entries(bodies)) {
    const source = `import {receiver} from "./receiver.mjs";
      export function load(input, recover) { try { ${body} } catch (error) { return recover(error); } }`;
    const fixture = join(root, name + '.ts');
    const original = join(root, name + '.mjs');
    writeFileSync(fixture, source);
    writeFileSync(original, source);
    const expected = (await import(pathToFileURL(original))).load;
    for (const opt of name === 'inside' ? [2] : [0, 2]) {
      const output = join(root, name + '-O' + opt);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=ts', '--target-api-version=18',
        `--opt-level=${opt}`, `--output=${abc}`, fixture]);
      execFileSync(engine, [abc, output, '--value-source']);
      const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = records.find(row => row.source_status !== 2);
      assert.ok(record?.source_complete, `${name}/O${opt} ${JSON.stringify(record?.source_failure)}`);
      const generated = join(output, record.source);
      const binding = join(dirname(generated), 'receiver.mjs');
      writeFileSync(binding, provider);
      const {install} = await import(pathToFileURL(binding));
      const actual = (await import(pathToFileURL(generated))).load;
      for (const flag of [0, 1]) for (const token of [null, undefined, 0, false, 'token']) {
        for (const fault of [null, 'flag', 'left', 'right', 'get', 'value', 'note', 'property', 'store', 'then', 'next', 'callback']) {
          assert.deepEqual(observe(actual, install, flag, token, fault),
            observe(expected, originalProvider.install, flag, token, fault), `${name}/O${opt}/${fault}`);
          ++compared;
        }
      }
    }
  }
  console.log(JSON.stringify({compared}));
} finally {
  rmSync(root, {recursive: true, force: true});
}
