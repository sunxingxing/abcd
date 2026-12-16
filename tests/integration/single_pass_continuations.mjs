// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const [structure, compiler] = process.argv.slice(2);
const directory = mkdtempSync(join(process.cwd(), 'abcd-single-pass-continuations-'));
const wrappedHandlers = depth => {
  let guarded = 'result = visit(item);';
  for (let level = 1; level <= depth; ++level)
    guarded = `try { ${guarded} } catch (error) { visit('handler ${level}'); visit(error); }`;
  return `export function wrappedHandlers${depth}(take, alternate, items, visit) {
    let result;
    for (const item of items) { visit('before'); ${guarded} visit('after'); break; }
    return result;
  }`;
};
const forwardBranches = (name, depth, terminal) => {
  let body = "result = visit(item); if (options.leave) break resume;";
  for (let level = 0; level < depth; ++level) {
    const leave = level === 0 ? "if (options.bypassCatch) break resume;" : "";
    body = `try { ${body} } catch (error) { visit('caught ${level}'); visit(error); ${leave} }`;
  }
  return `export function ${name}(options, items, visit) {
    let result;
    if (options.prelude) visit('prefix'); else visit('other prefix');
    if (options.take) {
      scan: for (const item of items) {
        resume: { ${body} visit('normal'); }
        ${terminal}
      }
    }
    visit('tail');
    return result;
  }`;
};
const source = `
${wrappedHandlers(2)}
${wrappedHandlers(3)}
${forwardBranches('forwardReturn', 1, `
    if (!options.stop) { visit('stay'); throw options.error; }
    visit('leave'); return visit('early');
`)}
${forwardBranches('forwardNested', 2, `
    if (!options.stop) { visit('stay'); throw options.error; }
    visit('leave'); break scan;
`)}
${forwardBranches('forwardBreak', 1, `
    if (options.stop) break scan;
    else { visit('stay'); break scan; }
`)}
export function wrappedTryExit(take, alternate, items, visit) {
  let result;
  for (const item of items) {
    visit('before');
    resume: {
      try {
        if (take) break resume;
        result = visit(item);
      } catch (error) {
        visit('handler 1');
        visit(error);
        if (alternate) break resume;
      }
      visit('normal');
    }
    visit('after');
    break;
  }
  return result;
}
export function shared(take, alternate, items, visit) {
  if (take) { for (const x of items) { visit(x); break; } }
  return visit("tail");
}
export function privateTail(take, alternate, items, visit) {
  if (take) { for (const x of items) { visit(x); break; } visit("inside"); }
  return visit("tail");
}
export function nested(take, alternate, items, visit) {
  if (take) {
    if (alternate) { for (const x of items) { visit(x); break; } }
    else { visit("bypass"); }
  }
  return visit("tail");
}
export function siblings(take, alternate, items, visit) {
  if (take) { for (const x of items) { visit(x); break; } }
  else { for (const y of items) { visit(y); break; } }
  return visit("tail");
}
export function nestedLoops(take, alternate, items, visit) {
  if (take) {
    for (const x of items) {
      for (const y of items) { visit(y); break; }
      break;
    }
  }
  return visit("tail");
}
export function closeReturn(take, alternate, items, visit) {
  for (const x of items.outer) {
    for (const y of items.inner) return visit(y);
    visit(x);
  }
  return visit("tail");
}
export function closeLabel(take, alternate, items, visit) {
  finish: for (const x of items.outer) {
    for (const y of items.inner) {
      visit(y);
      break finish;
    }
    visit(x);
  }
  return visit("tail");
}
export function closeCaught(take, alternate, items, visit) {
  try {
    for (const x of items.outer) {
      for (const y of items.inner) return visit(y);
      visit(x);
    }
  } catch (error) {
    return visit(error);
  }
  return visit("tail");
}
export function closeConditional(take, alternate, items, visit) {
  for (const x of items.outer) {
    if (x && take) {
      for (const y of items.inner) return visit(y);
    }
    visit(x);
  }
  return visit("tail");
}
export function closeConditionalLabel(take, alternate, items, visit) {
  finish: for (const x of items.outer) {
    if (take) {
      for (const y of items.inner) {
        visit(y);
        break finish;
      }
    }
    visit(x);
  }
  return visit("tail");
}
export function capturedLoopCut(take, alternate, items, visit) {
  let hits = 0;
  const observeHits = () => hits;
  scan: for (const x of items) {
    let i = 0;
    while (i < 3) {
      ++hits;
      visit(x);
      if (take && i === 1) break scan;
      ++i;
    }
    visit("inside");
    break;
  }
  visit(observeHits());
  return visit("tail");
}
export function doWhileLoopCut(take, alternate, items, visit) {
  try {
    scan: for (const x of items) {
      let i = 0;
      do {
        visit(x);
        if (take && i === 1) break scan;
        ++i;
      } while (i < 3);
      visit("inside");
      break;
    }
    return visit("tail");
  } catch (error) {
    return visit(error);
  }
}
export function resumeLoopHead(take, alternate, items, visit) {
  let rounds = 0;
  while (rounds < 2) {
    ++rounds;
    for (const value of items) { visit(value); break; }
  }
  return rounds;
}
export function resumeCapturedHead(take, alternate, items, visit) {
  let rounds = 0;
  const advance = () => ++rounds;
  while (rounds < 2) {
    advance();
    for (const value of items) { visit(value); break; }
  }
  return rounds;
}
export function resumeBeforeHead(take, alternate, items, visit) {
  let rounds = 0;
  while (rounds < 2) {
    ++rounds;
    for (const value of items) { visit(value); break; }
    visit("resume");
  }
  return rounds;
}
export function ordinaryInnerBreak(take, alternate, items, visit) {
  for (const x of items) {
    let i = 0;
    while (i < 3) {
      visit(x);
      if (take && i === 1) break;
      ++i;
    }
    visit("inside");
  }
  return visit("tail");
}
export function consecutive(take, alternate, items, visit) {
  for (const x of items) { visit(x); break; }
  for (const y of items) { visit(y); break; }
  return visit("tail");
}
export function earlyReturn(take, alternate, items, visit) {
  if (take) { for (const x of items) { if (alternate) return visit(x); visit(x); break; } }
  return visit("tail");
}
export function indexedCatch(items, visit, skip) {
  try {
    for (let i = 0; i < items.length; ++i) {
      if (skip(i)) continue;
      for (const x of items[i]) {
        if (skip(x)) return visit(x);
        return visit("other");
      }
    }
    return visit("tail");
  } catch (error) {
    return visit(error);
  }
}
export function indexedThrow(items, visit, skip) {
  for (let i = 0; i < items.length; ++i) {
    if (skip(i)) continue;
    for (const x of items[i]) {
      if (skip(x)) return visit(x);
      throw x;
    }
  }
  return visit("tail");
}
export function indexedBreak(items, visit, skip) {
  for (let i = 0; i < items.length; ++i) {
    if (skip(i)) break;
    for (const x of items[i]) return visit(x);
  }
  return visit("tail");
}
export function captured(take, alternate, items, visit) {
  let hits = 0;
  const getHits = () => hits;
  if (take) { for (const x of items) { ++hits; visit(x); break; } }
  return visit(getHits());
}
export async function suspended(take, alternate, items, visit) {
  if (take) { for (const x of items) { await visit(x); break; } }
  return visit("tail");
}
export function guarded(take, alternate, items, visit) {
  try {
    if (take) { for (const x of items) { visit(x); break; } }
    return visit("tail");
  } catch (error) {
    return visit(error);
  }
}`;
const load = text => import('data:text/javascript,' + encodeURIComponent(text));

async function observe(fn, take, alternate, empty, failure, name) {
  const events = [];
  const faults = Array.isArray(failure) ? failure : [failure];
  const markers = new Map(faults.filter(Boolean).map(fault => [fault, Symbol(fault)]));
  const thrown = new Map(Array.from(markers, ([fault, marker]) => [marker, fault]));
  const record = event => {
    events.push(event);
    if (markers.has(event)) throw markers.get(event);
  };
  const iterable = (prefix, empty) => ({
    [Symbol.iterator]() {
      record(prefix + 'acquire');
      let done = empty;
      const iterator = {
        next() {
          assert.equal(this, iterator);
          record(prefix + 'next');
          const result = {done, value: 'item'};
          done = true;
          return result;
        },
        get return() {
          record(prefix + 'get return');
          return function close() {
            assert.equal(this, iterator);
            record(prefix + 'return');
            return faults.includes(prefix + 'primitive close') ? null : {};
          };
        },
      };
      return iterator;
    },
  });
  const items = Object.assign(iterable('', empty),
    {outer: iterable('outer ', empty), inner: iterable('inner ', alternate)});
  const describe = value => thrown.has(value) ? `caught ${thrown.get(value)}` :
    value instanceof TypeError ? 'TypeError' : value;
  const visit = value => {
    record(describe(value));
    if (name === 'suspended' && value === 'item') return Promise.resolve().then(() => record('resume'));
    return events.length;
  };
  try {
    if (name.startsWith('forward')) {
      const options = {take, prelude: alternate, leave: !alternate,
        bypassCatch: alternate, stop: !alternate, error: 'terminal error'};
      return {result: fn(options, items, visit), events};
    }
    if (name.startsWith('indexed')) {
      const rows = [iterable('', empty), iterable('second ', alternate)];
      const skip = value => {
        record(`skip ${value}`);
        return (value === 0 && take) || (value === 'item' && alternate);
      };
      return {result: fn(rows, visit, skip), events};
    }
    return {result: await fn(take, alternate, items, visit), events};
  } catch (error) {
    if (name === 'indexedThrow' && error === 'item') return {threw: error, events};
    if (name.startsWith('forward') && error === 'terminal error') return {threw: error, events};
    if (!thrown.has(error))
      assert.ok(error instanceof TypeError && faults.some(fault => fault?.endsWith('primitive close')));
    return {threw: describe(error), events};
  }
}

try {
  const input = join(directory, 'probe.js');
  writeFileSync(input, source);
  const original = await load(source);
  for (const opt of [0, 1, 2]) {
    const abc = join(directory, 'O' + opt + '.abc');
    const output = join(directory, 'O' + opt);
    execFileSync(compiler, ['--module', '--merge-abc', '--extension=js',
      '--target-api-version=18', '--record-name=probe', '--opt-level=' + opt, '--output=' + abc, input]);
    execFileSync(structure, [abc, output, '--value-source', '--debug-artifacts', '--workers', '8']);
    const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
    const row = manifest.records.find(r => r.source_status !== 2);
    assert.equal(row?.source_complete, true, JSON.stringify(row?.source_failure));
    const actual = await load(readFileSync(join(output, row.source), 'utf8'));
    assert.deepEqual(Object.keys(actual), Object.keys(original));
    let count = 0;
    for (const name of Object.keys(original)) {
      const failures = name.startsWith('forward')
        ? [undefined, 'acquire', 'next', 'prefix', 'other prefix', 'item', 'normal', 'stay',
          'leave', 'early', 'get return', 'return', 'primitive close', 'tail',
          ['item', 'caught 0'], ['item', 'caught 0', 'caught 1'], ['stay', 'return']]
        : name.startsWith('wrapped')
        ? [undefined, 'acquire', 'next', 'before', 'item', 'normal', 'after', 'get return', 'return',
          'primitive close', ['item', 'handler 1'], ['item', 'handler 1', 'handler 2']]
        : name.startsWith('close')
        ? [undefined, 'item', 'tail', 'outer acquire', 'inner acquire', 'outer next', 'inner next',
          'outer get return', 'inner get return', 'outer return', 'inner return',
          'outer primitive close', 'inner primitive close',
          ['inner return', 'outer return'], ['item', 'inner return', 'outer return']]
        : name.startsWith('indexed')
          ? [undefined, 'skip 0', 'skip item', 'acquire', 'next', 'item', 'get return', 'return',
            'primitive close', 'other', 'second next', 'second return', 'tail']
          : [undefined, 'acquire', 'next', 'item', 'get return', 'return',
          'primitive close', 'inside', 'bypass', 'resume', 'tail'];
      for (const take of [false, true]) for (const alternate of [false, true]) {
        for (const empty of [false, true]) {
          for (const failure of failures) {
            const args = [take, alternate, empty, failure, name];
            assert.deepEqual(await observe(actual[name], ...args), await observe(original[name], ...args),
              JSON.stringify({name, take, alternate, empty, failure}));
            ++count;
          }
        }
      }
    }
    console.log(`O${opt}: ${count} iterator continuation comparisons`);
  }
} finally {
  rmSync(directory, {recursive: true, force: true});
}
