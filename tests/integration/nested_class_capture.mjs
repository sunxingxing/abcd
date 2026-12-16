// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {spawnSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [structure, compiler] = process.argv.slice(2);
const directory = mkdtempSync(join(tmpdir(), 'abcd-nested-class-capture-'));
const run = (program, args) => {
  const result = spawnSync(program, args, {encoding: 'utf8', timeout: 30000});
  assert.ifError(result.error);
  assert.equal(result.status, 0, result.stderr || result.stdout);
};
const importFile = path => import(pathToFileURL(path).href);

const cases = [
  {
    name: 'sibling-name-reservations',
    source: `export function factory(seed) {
      return class Ledger {
        local(n) { return seed + n; }
        external(n) { return $arg0(n) + $arg0(seed); }
        nested() { return class Row { read() { return $arg0(seed); } }; }
      };
    }`,
    exercise(factory) {
      const Ledger = factory(5);
      const ledger = new Ledger();
      const Row = ledger.nested();
      return [ledger.local(4), ledger.external(3), new Row().read()];
    },
  },
  {
    name: 'ordinary-creator',
    source: `export function factory(seed) {
      let total = seed;
      function make() {
        class First { add(value) { return total += value; } }
        class Second { read() { return total; } }
        return [First, Second];
      }
      return make;
    }`,
    exercise(factory) {
      const make = factory(11);
      const [First, Second] = make();
      const [Another, Shared] = make();
      const [Separate] = factory(23)();
      return [new First().add(5), new Shared().read(), new Another().add(-3),
        new Separate().add(0), new Second().read()];
    },
  },
  {
    name: 'ordinary-creator-tdz',
    source: `export function factory(seed, inspect) {
      function make() {
        class Reader { read() { return value; } }
        return Reader;
      }
      inspect(make);
      let value = seed;
      return make;
    }`,
    exercise(factory) {
      let escaped;
      const make = factory(31, create => {
        escaped = new (create())();
        assert.throws(() => escaped.read(), ReferenceError);
      });
      return [escaped.read(), new (make())().read()];
    },
  },
  {
    name: 'forwarding',
    source: `export function factory(seed) {
      let total = seed;
      return class Outer {
        static inner(step) {
          return class Middle {
            inner(delta) {
              if (delta) {
                return class Selected { read(input) { return $arg0(total += step + delta + input); } };
              }
              const independent = step;
              return class Separate { read(input) { return $arg0(independent + input); } };
            }
          };
        }
      };
    }`,
    exercise(factory) {
      const Middle = factory(11).inner(2);
      const instance = new Middle();
      const First = instance.inner(3);
      const Second = instance.inner(4);
      const Separate = instance.inner(0);
      const Other = new (factory(23).inner(5))().inner(6);
      return [new First().read(7), new Separate().read(8), new Second().read(9),
        new First().read(-1), new Other().read(1)];
    },
  },
  ...['read', 'write'].map(access => ({
    name: `tdz-${access}`,
    source: `export function factory(seed) {
      return class Outer {
        inner(invoke) {
          class Middle {
            inner(step) {
              return class Local { use() { return ${access === 'read' ? '$arg0(late + step)' : 'late = step'}; } };
            }
          }
          invoke(Middle);
          let late = seed;
          return Middle;
        }
      };
    }`,
    exercise(factory) {
      let escaped;
      const outer = new (factory(11))();
      const Middle = outer.inner(During => {
        escaped = new (new During().inner(7))();
        assert.throws(() => escaped.use(), ReferenceError);
      });
      return [escaped.use(), new (new Middle().inner(9))().use(), escaped.use()];
    },
  })),
  {
    name: 'skipped-initialization',
    source: `export function factory(seed) {
      let total = seed;
      return class Outer {
        static inner(step) {
          return class Middle {
            inner(delta) {
              if (delta) {
                return class First { read(input) { return $arg0(total += step + delta + input); } };
              }
              let total = step;
              return class Second { read(input) { return $arg0(total += input); } };
            }
          };
        }
      };
    }`,
    exercise(factory) {
      const middle = new (factory(11).inner(2))();
      const Uninitialized = middle.inner(3);
      assert.throws(() => new Uninitialized().read(1), ReferenceError);
      const Initialized = middle.inner(0);
      return [new Initialized().read(4), new Initialized().read(5)];
    },
    // A future recovery may emit the true path with a permanently uninitialized
    // cell. Until then, the capture proof must refuse that path explicitly.
    unprovedCapture: true,
  },
];

try {
  globalThis.$arg0 = value => value * 17;
  for (const {name, source, exercise, unprovedCapture} of cases) {
    const input = join(directory, `${name}.mjs`);
    writeFileSync(input, source);
    const expected = exercise((await importFile(input)).factory);
    const script = join(directory, `${name}.js`);
    writeFileSync(script, source);
    for (const api of [12, 18]) for (const optimize of [0, 1, 2]) {
      const stem = `${name}-api${api}-O${optimize}`;
      const abc = join(directory, `${stem}.abc`);
      const output = join(directory, stem);
      run(compiler, ['--module', '--merge-abc', '--extension=js',
        `--target-api-version=${api}`, `--opt-level=${optimize}`, `--output=${abc}`, script]);
      run(structure, [abc, output, '--debug-artifacts']);
      const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const row = manifest.records.find(record => record.source_status !== 2);
      if (unprovedCapture && row?.source_status === 3) {
        assert.equal(row.source_failure.class, 'unproved', JSON.stringify(row));
        assert.equal(row.source_complete, false, stem);
        assert.equal(row.source, undefined, stem);
        continue;
      }
      assert.ok(row?.source_complete && row.method_positions && row.entry_positions, JSON.stringify(row));
      if (name === 'forwarding') {
        const bytes = readFileSync(join(output, row.source));
        const {positions} = JSON.parse(readFileSync(join(output, row.method_positions)));
        const calls = positions.filter(({begin, end}) =>
          bytes.subarray(begin[0], end[0]).toString().startsWith('$arg0('));
        assert.equal(new Set(calls.map(({method}) => method)).size, 2, stem);
      }
      const {factory} = await importFile(join(output, row.source));
      assert.deepEqual(exercise(factory), expected, stem);
    }
  }
} finally {
  delete globalThis.$arg0;
  rmSync(directory, {recursive: true, force: true});
}
