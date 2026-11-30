import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const [engine, compiler] = process.argv.slice(2);
const update = 'const r = o.run(i++);';
const write = 'const x = n + 1; o.position = x;';
const finish = 'o.observe(i, r); return x;';
const variants = {
  later: `${update} ${write} ${finish}`,
  prior: `${write} ${update} ${finish}`,
  computed: `const r = o[o.key](i--); ${write} ${finish}`,
  caught: `try { ${update} ${write} ${finish} } catch (error) { return error; }`,
  indexed: `${update} ${write} const data = o.data; data[i++] = o.write(data, i); ${finish}`,
};
const fixtures = {...variants, literal: `${update} return [r, i];`};
const asModule = text => import('data:text/javascript;base64,' + Buffer.from(text).toString('base64'));

function observe(run, input, options) {
  const events = [];
  const fault = Symbol('original abrupt completion');
  const at = (site, value) => {
    events.push(site);
    if (site === options.stop) throw fault;
    return value;
  };
  const receiver = {};
  const data = new Proxy({}, {set(object, property, value) {
    at(['write element', property, value]);
    return Reflect.set(object, property, value);
  }});
  const inputValue = input === 'coercible' ? {[Symbol.toPrimitive]() {
    at('index conversion');
    if (options.replace) Object.defineProperty(receiver, 'run', {value() { return at('replacement'); }});
    return 3;
  }} : input;
  const amount = {[Symbol.toPrimitive]() { return at('amount conversion', 10); }};
  Object.defineProperties(receiver, {
    key: {get() { return at('key read', {[Symbol.toPrimitive]() { return at('key conversion', 'run'); }}); }},
    run: {configurable: true, get() {
      return at('member read', options.noncallable ? 9 : function (oldValue) {
        at(this === receiver ? 'member call' : 'wrong member receiver');
        events.push(['old value', oldValue]);
        return oldValue;
      });
    }},
    position: {set(value) { at('setter'); events.push(['position', value, this === receiver]); }},
    data: {get() { return at('data read', data); }},
    write: {value(array, index) { at('rhs call'); events.push(['rhs', this === receiver, array === data, index]); return 91; }},
    observe: {value(next, result) { at('observe'); events.push(['later values', this === receiver, next, result]); }},
  });
  const report = value => value === fault ? 'original throw' : value instanceof TypeError ? 'TypeError' : value;
  try {
    return {events, returned: report(run(receiver, inputValue, amount))};
  } catch (error) {
    assert.ok(error === fault || error instanceof TypeError);
    return {events, threw: report(error)};
  }
}

const scratch = mkdtempSync(join(process.cwd(), 'abcd-postfix-assignment-retry-'));
let compared = 0;
try {
  for (const [name, body] of Object.entries(fixtures)) {
    const source = `export function run(o, i, n) { ${body} }`;
    const original = (await asModule(source)).run;
    const input = join(scratch, `${name}.js`);
    writeFileSync(input, source);
    for (const version of [12, 18]) for (const opt of [0, 2]) {
      const label = `${name}-api${version}-O${opt}`;
      const output = join(scratch, label);
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', `--target-api-version=${version}`,
        `--opt-level=${opt}`, `--output=${output}.abc`, input]);
      execFileSync(engine, [`${output}.abc`, output, '--debug-artifacts', '--workers', '1']);
      const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const [record] = manifest.records.filter(item => item.source_status !== 2);
      if (name === 'literal') {
        assert.equal(record.source_status, 3, label);
        assert.equal(record.source_failure.call_reference.kind, 1, label);
        continue;
      }
      assert.equal(record.source_complete, true, `${label}: ${JSON.stringify(record.source_failure)}`);
      const recovered = (await asModule(readFileSync(join(output, record.source)))).run;
      for (const value of [2, -0, 3n, '4', 'coercible', Symbol('invalid numeric input')]) {
        for (const options of [{}, {replace: true}, {noncallable: true}]) {
          const expected = observe(original, value, options);
          assert.deepEqual(observe(recovered, value, options), expected, label);
          ++compared;
          const sites = new Set(expected.events.filter(event => typeof event === 'string'));
          for (const stop of sites) {
            assert.deepEqual(observe(recovered, value, {...options, stop}),
              observe(original, value, {...options, stop}), `${label} ${stop}`);
            ++compared;
          }
        }
      }
    }
  }
  const original = (await asModule(`export function run(o, i, n) { ${variants.later} }`)).run;
  for (const wrong of ['const r = (0, o.run)(i++);', 'const old = i++; const r = o.run(old);', 'const r = o.run(++i);']) {
    const mutated = (await asModule(`export function run(o, i, n) { ${wrong} ${write} ${finish} }`)).run;
    assert.notDeepEqual(observe(mutated, 'coercible', {replace: true}), observe(original, 'coercible', {replace: true}));
  }
  console.log(`${compared} postfix and assignment rollback comparisons`);
} finally {
  rmSync(scratch, {recursive: true, force: true});
}
