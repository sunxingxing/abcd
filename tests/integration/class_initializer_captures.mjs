import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [structure, compiler] = process.argv.slice(2);
const root = mkdtempSync(join(tmpdir(), 'abcd-class-initializer-captures-'));
const exportModule = (name, source, optimization) => {
  const path = join(root, name + '.js');
  const abc = join(root, name + '.abc');
  const output = join(root, name);
  writeFileSync(path, source);
  execFileSync(compiler, ['--module', '--merge-abc', '--target-api-version=12',
    '--opt-level=' + optimization, '--output=' + abc, path]);
  execFileSync(structure, [abc, output, '--value-source']);
  const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
  const record = manifest.records.find(record => record.source_status !== 2);
  return {record, output};
};
const read = ({record, output}) => {
  assert.ok(record?.source_complete, JSON.stringify(record));
  return import(pathToFileURL(join(output, record.source)));
};

const siblingClasses = middle => `
  export class First {
    static own = First;
    static trace = globalThis.mark('first');
  }
  export class Second {
    ${middle}
    static trace = globalThis.mark('second');
  }
  export class Third {
    static own = Third;
    static first = First.own;
    static trace = globalThis.mark('third');
  }
`;

try {
  for (const optimization of [0, 2]) {
    const suffix = '-O' + optimization;
    const {Fields, values, set} = await read(exportModule('capture' + suffix, `
      class Local {}
      let current = 1;
      const trace = [];
      function read() { trace.push(current); return current; }
      export class Fields {
        static first = read();
        static { current = 2; }
        static second = read();
        static type = Local;
        static member = new Local();
        instance = current;
      }
      export function set(value) { current = value; }
      export function values() { return trace; }
    `, optimization));

    assert.equal(Fields.first, 1);
    assert.equal(Fields.second, 2);
    assert.equal(Fields.member.constructor, Fields.type);
    assert.deepEqual(values(), [1, 2]);
    const first = new Fields();
    const marker = {};
    set(marker);
    assert.equal(new Fields().instance, marker);
    assert.equal(first.instance, 2);
    assert.equal(Fields.second, 2);
    assert.deepEqual(values(), [1, 2]);

    const localClass = exportModule('captured-local' + suffix, `
      class Local {
        static value = globalThis.mark(Local);
        static self() { return Local; }
      }
      export const getLocal = () => Local;
    `, optimization);
    assert.ok(localClass.record.source_complete, JSON.stringify(localClass.record));
    const localUrl = pathToFileURL(join(localClass.output, localClass.record.source));
    for (const throws of [false, true]) {
      const failure = new Error('static initializer');
      const observed = [];
      globalThis.mark = value => {
        observed.push(value);
        if (throws) throw failure;
        return {value};
      };
      try {
        localUrl.searchParams.set('throws', throws);
        const module = import(localUrl.href);
        if (throws) await assert.rejects(module, error => error === failure);
        else {
          const recovered = await module;
          assert.deepEqual(Object.keys(recovered), ['getLocal']);
          const Local = recovered.getLocal();
          assert.equal(Local, observed[0]);
          assert.equal(Local.self(), Local);
          assert.equal(Local.value.value, Local);
        }
        assert.equal(observed.length, 1);
      } finally {
        delete globalThis.mark;
      }
    }

    const late = exportModule('tdz' + suffix, `
      export default class Fields { static value = Later; }
      class Later {}
    `, optimization);
    if (late.record.source_complete)
      await assert.rejects(read(late), ReferenceError);
    else
      assert.equal(late.record.source_status, 3);

    // Static bodies that refer to their own class need scoped proofs. A
    // Closed body in the same creator must also get its order certified.
    for (const [name, middle, local] of [
      ['scoped', 'static own = Second;'],
      ['mixed', 'static read() { return Second; }'],
      ['localField', 'static own = Second;', true],
      ['localBlock', 'static { this.own = Second; }', true],
    ]) {
      let source = siblingClasses(middle);
      if (local) source = source.replace('export class Second', 'class Second') +
        '\nexport function readSecond() { return Second; }';
      const exported = exportModule(name + suffix, source, optimization);
      assert.ok(exported.record?.source_complete, JSON.stringify(exported.record));
      const url = pathToFileURL(join(exported.output, exported.record.source));
      const order = ['first', 'second', 'third'];
      for (const stop of ['', ...order]) {
        const seen = [];
        const failure = new Error(stop);
        globalThis.mark = value => {
          seen.push(value);
          if (value === stop) throw failure;
          return seen.length;
        };
        try {
          url.searchParams.set('stop', stop);
          const module = import(url.href);
          if (stop) {
            await assert.rejects(module, error => error === failure);
            assert.deepEqual(seen, order.slice(0, order.indexOf(stop) + 1));
          } else {
            const recovered = await module;
            const {First, Third} = recovered;
            const Second = local ? recovered.readSecond() : recovered.Second;
            assert.deepEqual(seen, order);
            assert.deepEqual([First.trace, Second.trace, Third.trace], [1, 2, 3]);
            assert.equal(First.own, First);
            assert.equal(name === 'mixed' ? Second.read() : Second.own, Second);
            assert.equal(Third.own, Third);
            assert.equal(Third.first, First);
          }
        } finally {
          delete globalThis.mark;
        }
      }
    }
  }
} finally {
  rmSync(root, {recursive: true, force: true});
}
