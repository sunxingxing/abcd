import assert from 'node:assert/strict';
import fs from 'node:fs';

const moduleUrl = input => `data:text/javascript;base64,${Buffer.from(input).toString('base64')}`;
const source = fs.readFileSync(process.argv[2], 'utf8');
const original = await import(moduleUrl(source));
const emitted = process.argv[3] && await import(moduleUrl(fs.readFileSync(process.argv[3])));
const unlabelled = await import(moduleUrl(source.replaceAll('break exit;', 'break;')));

function observe(fn, stop, condition, bodyError, closeMode, nextError) {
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
    quit: x => run('quit', x === stop, x), step: x => run('step', 3, x),
    exhausted: () => run('exhausted', 5), mid: () => run('mid', 7),
    kind: x => run('kind', x === stop ? 1 : x === 1 ? 2 : 0, x),
    save: x => run('save', 47, x), keep: x => run('keep', 53, x),
    child: x => iterable(`inner:${x}`, [x, x + 10]),
    test: () => run('test', condition), yes: () => run('yes', 11), no: () => run('no', 13),
    end: () => run('end', 17)
  };
  try { return { log, value: fn(iterable('outer', [0, 1, 2]), effects) }; }
  catch (error) {
    const kind = error === failure ? 'body' : error === closeFailure ? 'close' :
        error === advanceFailure ? 'next' : error?.name;
    return { log, error: kind };
  }
}

let cases = 0;
for (const name of Object.keys(original)) {
  const breaks = [0, true, '', 'object', false];
  assert.notDeepEqual(observe(original[name], ...breaks), observe(unlabelled[name], ...breaks));
  for (const stop of [-1, 0, 1, 11]) for (const condition of [false, true])
    for (const bodyError of ['', 'quit', 'step'])
      for (const closeMode of ['object', 'missing', 'null', 'getter', 'call', 'primitive'])
        for (const nextError of [false, true]) {
          const args = [stop, condition, bodyError, closeMode, nextError];
          if (emitted) assert.deepEqual(observe(emitted[name], ...args), observe(original[name], ...args), name);
          cases++;
        }
}
console.log(JSON.stringify({ cases, decompiled: Boolean(emitted) }));
