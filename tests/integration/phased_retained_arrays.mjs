import assert from 'node:assert/strict';
import { execFileSync } from 'node:child_process';
import { mkdtempSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { pathToFileURL } from 'node:url';

const [engine, compiler] = process.argv.slice(2);
const call = `target.getInstance(input.model, {
  layoutWidth: width || input.width,
  onEvent: () => input.event(),
  onJsAPIEvent: value => input.api(value),
})`;
const observe = 'input.first(list); return list;';
const variants = {
  single: `const list = [${call}]; ${observe}`,
  firstCall: `const list = [${call}, input.after()]; ${observe}`,
  twoCalls: `const list = [${call}, ${call}]; ${observe}`,
  laterAwait: `const list = [${call}];
    if (input.flag) await input.standby(list); ${observe}`,
  awaitElement: `const list = [input.before(),
    input.flag ? await input.left() : input.right(), input.after()]; ${observe}`,
  objectElement: `const list = [{key: 'first', value: input.before()},
    input.flag ? await input.left() : input.right(), input.after()]; ${observe}`,
  loop: `let result;
    for (let i = 0; i < 3; i++) {
      const list = [${call}, input.after()]; input.first(list); result = list;
    }
    return result;`,
  nestedHandler: `try { const list = [${call}]; ${observe} }
    catch (error) { input.inner(error); throw error; }`,
};
const optimizedVariants = {
  firstOptional: `const list = await target.submit([input.optional?.(), input.after()]); ${observe}`,
  middleOptional: `const list = await target.submit([input.before(), input.optional?.(), input.after()]); ${observe}`,
};

async function exercise(run, flag, width, fails, hostile = false) {
  let trace = '';
  let count = 0;
  let first;
  let awaited;
  let setterHits = 0;
  const failure = {};
  const model = {};
  const event = name => {
    trace += name + ';';
    if (++count === fails) throw failure;
  };
  const target = {};
  const invoke = function (value, options) {
    if (this !== target || value !== model) throw new Error('wrong Reference');
    event('call');
    options.onEvent();
    options.onJsAPIEvent(options.layoutWidth);
    return options.layoutWidth;
  };
  const replacement = function (value, options) {
    event('replacement');
    return invoke.call(this, value, options);
  };
  Object.defineProperty(target, 'getInstance', {
    configurable: true, get() { event('callee'); return invoke; },
  });
  const submit = function (list) {
    assert.equal(this, target);
    event('submit');
    return list;
  };
  Object.defineProperty(target, 'submit', {
    configurable: true, get() { event('submit getter'); return submit; },
  });
  const input = {
    get flag() { event('flag'); return flag; },
    get model() { event('model'); return model; },
    get width() {
      event('width');
      Object.defineProperty(target, 'getInstance', { value: replacement });
      return 17;
    },
    get optional() {
      event('optional getter');
      Object.defineProperty(target, 'submit', {
        value() { throw new Error('member Reference was read again'); },
      });
      if (!flag) return width ? null : undefined;
      return function () {
        assert.equal(this, input);
        event('optional invocation');
        return width;
      };
    },
    event() { event('callback'); },
    api(value) { event('api=' + value); },
    before() { event('before'); return 1; },
    after() { event('after'); return 2; },
    async left() { event('left'); return 3; },
    right() { event('right'); return 4; },
    async standby(list) { event('standby'); awaited = list; },
    first(list) {
      event('expose');
      if (list === first || (awaited && awaited !== list)) throw new Error('wrong array identity');
      first = list;
    },
    inner(error) {
      if (error !== failure) throw error;
      event('inner catch');
    },
    recover(error) {
      if (error !== failure) throw error;
      event('catch');
      return failure;
    },
  };

  // Native own-index definition bypasses the inherited setter. An indexed
  // assignment would call it. Keep array writes out of the observation code.
  if (hostile) Object.defineProperty(Array.prototype, '0', {
    configurable: true, set() { ++setterHits; throw new Error('indexed Set'); },
  });
  let result;
  try { result = await run(target, input, width); }
  finally { if (hostile) delete Array.prototype[0]; }
  assert.equal(setterHits, 0);
  if (result === failure) return { trace, count, completion: 'catch' };
  assert.equal(result, first);
  assert.equal(Object.getPrototypeOf(result), Array.prototype);
  for (let index = 0; index < result.length; ++index) {
    assert.deepEqual(Object.getOwnPropertyDescriptor(result, String(index)), {
      value: result[index], writable: true, enumerable: true, configurable: true,
    });
  }
  return { trace, count, result };
}

const work = mkdtempSync(join(tmpdir(), 'abcd-retained-arrays-'));
try {
  let cases = 0;
  for (const [name, body] of Object.entries({ ...variants, ...optimizedVariants })) {
    const signature = body.includes('await ') ? 'async function' : 'function';
    const source = `export ${signature} run(target, input, width) {
      try { ${body} } catch (error) { return input.recover(error); }
    }`;
    const input = join(work, name + '.js');
    writeFileSync(input, source);
    const original = (await import('data:text/javascript;base64,' + Buffer.from(source).toString('base64'))).run;
    // O0 preserves extra callee/receiver snapshots in the optional-call
    // lowering. These cases exercise the O2 predicate save in a private field.
    for (const level of name in optimizedVariants ? [2] : [0, 2]) {
      const output = join(work, name + '-O' + level);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', '--extension=js', '--target-api-version=12',
        `--opt-level=${level}`, '--output=' + abc, input]);
      execFileSync(engine, [abc, output, '--value-source']);
      const records = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8')).records;
      const record = records.find(entry => entry.source_status !== 2);
      assert.equal(record.source_status, 0, JSON.stringify({ name, level, failure: record.source_failure }));
      const actual = (await import(pathToFileURL(join(output, record.source)))).run;
      for (const flag of [false, true]) for (const width of [0, 9]) {
        const expected = await exercise(original, flag, width, -1);
        assert.deepEqual(await exercise(actual, flag, width, -1), expected);
        assert.deepEqual(await exercise(actual, flag, width, -1, true), expected);
        cases += 2;
        for (let fail = 1; fail <= expected.count; ++fail) {
          assert.deepEqual(await exercise(actual, flag, width, fail), await exercise(original, flag, width, fail));
          ++cases;
        }
      }
    }
  }
  console.log(JSON.stringify({ cases }));
} finally {
  rmSync(work, { recursive: true, force: true });
}
