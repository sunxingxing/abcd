import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';

const [structure, compiler, disassemble] = process.argv.slice(2);
const root = mkdtempSync(join(tmpdir(), 'abcd-computed-literal-'));
const cases = [
  ['conditional-value', '[keys.reason]: input.reason ? input.left : input.right'],
  ['caught-conditional-value', '[keys.reason]: input.reason ? input.left : input.right', true],
  ['conditional-key', '[input.reason ? keys.reason : keys.backup]: input.right'],
  ['conditional-key-and-value', '[input.reason ? keys.reason : keys.backup]: input.reason ? input.left : input.right'],
  ['logical-value', '[keys.reason]: input.reason || input.right'],
  ['optional-value', '[keys.reason]: input.reason?.value'],
  ['nullish-value', '[keys.reason]: input.reason ?? input.right'],
  ['joint-computed-value', "['subRecId']: data?.subRecId ?? fallback", false, true],
  ['joint-computed-key', '[keys?.subRecId ?? fallback]: data.item', false, true],
];
const marker = {};
const symbol = Symbol('field');
const asModule = source => import('data:text/javascript,' + encodeURIComponent(source));

function observe(select, failure, reason, labels, joint) {
  const events = [];
  function read(object, values) {
    return new Proxy(values, {get(target, key) {
      const event = `${object}.${key}`;
      events.push(event);
      if (event === failure) throw marker;
      return target[key];
    }});
  }
  try {
    const result = joint
      ? select(read('input', {ident: reason, parent: 2, subRecId: reason, item: 7, nested: null}),
        read('keys', {...labels, subRecId: labels.reason}), read('helper', {
          zero: 0, prior() {}, identity(value) { return value; }, defaultCategory: 'fallback',
        }))
      : select(read('keys', labels), read('input', {code: 1, reason, left: 2, right: 3}));
    if (result === marker) return {events, caught: true};
    assert.equal(Object.getPrototypeOf(result), Object.prototype);
    return {events, entries: Reflect.ownKeys(result).map(key => [key, result[key]])};
  } catch (error) {
    assert.equal(error, marker);
    return {events, threw: true};
  }
}

function compile(input, output, api, opt, extension) {
  execFileSync(compiler, ['--module', '--merge-abc', `--extension=${extension}`,
    `--target-api-version=${api}`, `--opt-level=${opt}`, `--output=${output}`, input]);
}

function computedDefinitions(abc) {
  const assembly = abc + '.pa';
  execFileSync(disassemble, [abc, assembly]);
  const source = readFileSync(assembly, 'utf8');
  return (source.match(/^\s+callruntime\.definefieldbyvalue /gm) ?? []).length;
}

try {
  let comparisons = 0;
  for (const [name, field, caught, joint] of cases) {
    const body = `return {[keys.code]: input.code, ${field}};`;
    const source = joint ? `export function select(data, keys, helper) {
      const fallback = helper.zero;
      helper.prior(fallback);
      return {['ident']: data?.ident ?? '', ['parent']: helper.identity(data?.parent),
        ${field}, ['category']: data?.nested?.category ?? helper.defaultCategory};
    }` : `export function select(keys, input) {
      ${caught ? `try { ${body} } catch (error) { return error; }` : body}
    }`;
    const {select: original} = await asModule(source);
    const input = join(root, name + '.js');
    writeFileSync(input, source);
    for (const api of joint ? [18] : [12, 18]) for (const opt of [0, 2]) {
      const output = join(root, `${name}-API${api}-O${opt}`);
      const abc = output + '.abc';
      compile(input, abc, api, opt, 'js');
      execFileSync(structure, [abc, output, '--value-source', '--workers', '8', '--debug-artifacts']);
      const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = manifest.records.find(record => record.source_status !== 2);
      assert.ok(record?.source_complete, `${name}/O${opt}: ${JSON.stringify(record?.source_failure)}`);
      // Dynamic coercion belongs after the RHS in Ark. The native artifact
      // round-trips that opcode. Node checks behavior with primitive keys,
      // where ToPropertyKey cannot invoke user code between those reads.
      if (!joint) assert.equal(record.source_language, 'arkts');
      const artifact = join(output, record.source);
      assert.equal(computedDefinitions(abc), joint ? 4 : 2);
      if (!joint) {
        const rebuilt = output + '-rebuilt.abc';
        compile(artifact, rebuilt, api, opt, 'ts');
        assert.equal(computedDefinitions(rebuilt), 2);
      }
      const {select: restored} = await asModule(readFileSync(artifact, 'utf8'));
      for (const value of [null, undefined, false, 0, {value: 7}]) {
        for (const labels of [
          {code: '__proto__', reason: symbol, backup: 'unused'},
          {code: 'same', reason: 'same', backup: 'same'},
        ]) for (const failure of [
          null, 'keys.code', 'input.code', 'keys.reason', 'keys.backup',
          'input.reason', 'input.left', 'input.right',
          ...(joint ? ['helper.zero', 'helper.prior', 'input.ident', 'input.parent', 'input.subRecId',
            'keys.subRecId', 'input.item', 'input.nested', 'helper.defaultCategory'] : []),
        ]) {
          assert.deepEqual(observe(restored, failure, value, labels, joint),
            observe(original, failure, value, labels, joint), `${name}/API${api}/O${opt}/${failure}`);
          comparisons++;
        }
      }
    }
  }
  console.log(JSON.stringify({comparisons}));
} finally {
  rmSync(root, {recursive: true, force: true});
}
