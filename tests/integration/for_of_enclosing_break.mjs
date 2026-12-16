// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import fs from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';

const moduleUrl = input => `data:text/javascript;base64,${Buffer.from(input).toString('base64')}`;

async function observe(fn, stop, condition, bodyError, closeMode, nextError) {
  const log = [];
  const failure = Symbol('body'), closeFailure = Symbol('close'), advanceFailure = Symbol('next');
  const iterable = (key, items) => ({
    [Symbol.iterator]() {
      log.push(['iterator', key]);
      let index = 0;
      const iterator = {
        get next() {
          log.push(['get next', key]);
          return function () {
            log.push(['next', key, this === iterator]);
            if (nextError && index === 1) throw advanceFailure;
            const done = index === items.length;
            return { done, get value() { log.push(['value', key, index]); return items[index++]; } };
          };
        },
        get return() {
          log.push(['get return', key]);
          if (closeMode === 'getter') throw closeFailure;
          if (closeMode === 'missing') return undefined;
          if (closeMode === 'null') return null;
          return function () {
            log.push(['return', key, this === iterator]);
            if (closeMode === 'call') throw closeFailure;
            return closeMode === 'primitive' ? 5 : {};
          };
        }
      };
      return iterator;
    }
  });
  let turns = 0, middle = 0;
  const run = (name, result, x) => {
    log.push([name, x]);
    if (bodyError === name) throw failure;
    return result;
  };
  const effects = {
    again: () => run('again', turns++ < 2), more: () => run('more', middle++ < 2),
    quit: (x, i) => run('quit', x === stop, [x, i]),
    step: (x, i) => {
      const value = run('step', 3, [x, i]);
      return bodyError === 'await' ? Promise.reject(failure) : value;
    },
    exhausted: i => run('exhausted', 5, i), mid: () => run('mid', 7),
    limit: () => run('limit', 2), prefix: i => run('prefix', 0, i), after: i => run('after', 0, i),
    kind: x => run('kind', x === stop ? 1 : x === 1 ? 2 : 0, x),
    save: x => run('save', 47, x), keep: x => run('keep', 53, x),
    child: x => iterable(`inner:${x}`, [x, x + 10]),
    values: x => {
      const items = run('values', x === 0 ? [] : [x, x + 10], x);
      return Object.assign(iterable(`selected:${x}`, items), items, {length: items.length});
    },
    test: () => run('test', condition), yes: () => run('yes', 11), no: () => run('no', 13),
    end: () => run('end', 17)
  };
  try { return { log, value: await fn(iterable('outer', [0, 1, 2]), effects) }; }
  catch (error) {
    const kind = error === failure ? 'body' : error === closeFailure ? 'close' :
        error === advanceFailure ? 'next' : error?.name;
    return { log, error: kind };
  }
}

async function compare(source, emitted, label) {
  const original = await import(moduleUrl(source));
  const unlabelled = source.includes('break exit;') &&
    await import(moduleUrl(source.replaceAll('break exit;', 'break;')));
  let cases = 0;
  for (const name of Object.keys(original)) {
    const breaks = [0, true, '', 'object', false];
    if (unlabelled) assert.notDeepEqual(await observe(original[name], ...breaks), await observe(unlabelled[name], ...breaks));
    const bodyErrors = ['', 'quit', 'step'];
    if (original[name].constructor.name === 'AsyncFunction') bodyErrors.push('await');
    for (const stop of [-1, 0, 1, 11]) for (const condition of [false, true])
      for (const bodyError of bodyErrors)
        for (const closeMode of ['object', 'missing', 'null', 'getter', 'call', 'primitive'])
          for (const nextError of [false, true]) {
            const args = [stop, condition, bodyError, closeMode, nextError];
            if (emitted) assert.deepEqual(await observe(emitted[name], ...args), await observe(original[name], ...args),
              `${label}/${name}/${args.join('/')}`);
            cases++;
          }
  }
  return cases;
}

if (process.argv[2] === '--compile') {
  const [engine, compiler] = process.argv.slice(3);
  const root = fs.mkdtempSync(join(tmpdir(), 'abcd-enclosing-loop-'));
  const body = 'for (const x of xs) { if (o.quit(x, i)) break exit; o.step(x, i); } o.exhausted(i);';
  const selected = (suspend, exit) => `const out = [];
    for (const x of xs) {
      const values = o.values(x);
      if (values.length <= 0) continue;
      if (o.test()) {
        for (const y of values) out.push(${suspend}o.step(y));
      } else out.push(${suspend}o.step(values[0]));
      ${exit}
    }
    return out;`;
  const fixtures = {
    lexical: `exit: for (let i = 0; i < o.limit(); ++i) { ${body} }`,
    multiple: `exit: for (let i = 0, offset = 3; i < o.limit(); ++i, offset += 2) {
      ${body.replace('o.step(x, i)', 'o.step(x, i + offset)')}
    }`,
    nested: `exit: for (let i = 0; i < o.limit(); ++i) {
      for (const x of xs) for (const y of o.child(x)) {
        if (o.quit(y, i)) break exit;
        o.step(y, i);
      }
      o.exhausted(i);
    }`,
    retained: `let i; i = 0; o.prefix(i); exit: for (; i < o.limit(); ++i) { ${body} } o.after(i);`,
    while: `let i = 0; exit: while (o.again()) { ${body} o.step(i++, i); }`,
    inner: `for (let i = 0; i < o.limit(); ++i) { ${body.replace('break exit;', 'break;')} }`,
    nestedExit: `for (const x of xs) {
      if (o.quit(x)) continue;
      for (const y of o.child(x)) {
        if (o.quit(y)) break;
        o.step(y);
      }
      o.save(x);
      break;
    }`,
    nestedExitInverted: `for (const x of xs) {
      if (o.quit(x)) continue;
      for (const y of o.child(x)) {
        if (!o.quit(y)) { o.step(y); continue; }
        break;
      }
      break;
    }`,
    nestedRepeat: `for (const x of xs) {
      if (o.quit(x)) continue;
      for (const y of o.child(x)) {
        if (o.quit(y)) break;
        o.step(y);
      }
      o.save(x);
    }`,
    selectedBreak: selected('', 'break;'),
    selectedReturn: selected('', 'return out;'),
    selectedAsync: selected('await ', 'break;'),
    selectedAsyncTail: selected('await ', 'o.after(x); break;'),
    selectedAsyncNext: selected('await ', 'o.after(x);'),
  };
  let cases = 0;
  try {
    for (const [name, loop] of Object.entries(fixtures)) {
      const source = `export ${loop.includes('await ') ? 'async ' : ''}function run(xs, o) { ${loop} return o.end(); }`;
      const file = join(root, name + '.js');
      fs.writeFileSync(file, source);
      for (const api of [17, 24]) for (const level of [0, 1, 2]) {
        const label = `${name}-${api}-O${level}`;
        const output = join(root, label);
        const abc = output + '.abc';
        execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', `--record-name=${name}`,
          `--target-api-version=${api}`, `--opt-level=${level}`, `--output=${abc}`, file]);
        execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts', '--value-source']);
        const manifest = JSON.parse(fs.readFileSync(join(output, 'manifest.json'), 'utf8'));
        const [record] = manifest.records.filter(row => row.source_status !== 2);
        assert.equal(record?.source_complete, true, `${label}: ${JSON.stringify(record?.source_failure ?? record?.source_causes)}`);
        const emitted = await import(moduleUrl(fs.readFileSync(join(output, record.source))));
        cases += await compare(source, emitted, label);
      }
    }
    console.log(JSON.stringify({cases, decompiled: true}));
  } finally { fs.rmSync(root, {recursive: true, force: true}); }
} else {
  const source = fs.readFileSync(process.argv[2], 'utf8');
  const emitted = process.argv[3] && await import(moduleUrl(fs.readFileSync(process.argv[3])));
  console.log(JSON.stringify({cases: await compare(source, emitted, 'fixture'), decompiled: Boolean(emitted)}));
}
