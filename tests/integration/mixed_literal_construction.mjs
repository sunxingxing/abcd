import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, compiler] = process.argv.slice(2);
const root = mkdtempSync(join(tmpdir(), 'abcd-mixed-literal-construction-'));
const variants = {
  array: '[mark(0)]',
  object: '{own: mark(0)}',
  nested: '[{own: mark(0)}, [mark(1)]]',
  called: 'service.wrap([mark(0), mark(1)])',
};
const checkedVariants = {
  checkedArgument: 'return sink.send({items: [{label: choose ? left() : right(), details: service.wrap([mark(0), mark(1)])}]});',
  checkedReturn: 'return [{label: choose ? left() : right(), details: service.wrap([mark(0)])}];',
  selectedFields: `return sink.send({
    size: input.size ?? choose,
    spacing: input.spacing ?? 0,
    style: service.wrap(input.style ?? ''),
    weight: service.wrap(input.weight ?? ''),
    family: input.family ?? '',
    marker: mark
  });`,
};
const selectedCaption = 'input.missing || input.leading ? "@" + input.name + ":" + input.data?.title : input.data?.title';
const childFields = 'font: { size: 12 }, own: input.brand ? "right" : input.secondary, align: input.align';
const independentObject = `{ caption: ${selectedCaption}, actor: mark(0), button: { enabled: true }, style: { ${childFields} } }`;
const independentVariants = {
  independentReturn: `return ${independentObject};`,
  independentConstructor: `return new sink.View(choose, ${independentObject});`,
};

function trace(run, choose, fault, early, caption) {
  const events = [];
  const sentinel = new RangeError('sentinel');
  const first = {};
  const second = {};
  const event = (name, value) => {
    events.push(name);
    if (name === fault) throw sentinel;
    return value;
  };
  const mark = index => event('mark ' + index, index === 0 ? first : second);
  function describe(value) {
    if (value === first) return 'first identity';
    if (value === second) return 'second identity';
    if (value === mark) return 'mark identity';
    if (value === null || typeof value !== 'object') return value;
    return [Array.isArray(value), Reflect.ownKeys(value).map(key => {
      const {value: property, writable, enumerable, configurable} = Object.getOwnPropertyDescriptor(value, key);
      return [key, describe(property), writable, enumerable, configurable];
    })];
  }
  const service = {
    get wrap() { return event('get wrap', function (value) {
      events.push(['wrap receiver', this === service]);
      return event('wrap', value);
    }); },
  };
  const input = {
    get size() { return event('get size', choose ? null : first); },
    get spacing() { return event('get spacing', choose ? second : undefined); },
    get style() { return event('get style', choose ? first : null); },
    get weight() { return event('get weight', choose ? '' : second); },
    get family() { return event('get family', choose ? undefined : false); },
    get missing() { return event('get missing', caption === 'short'); },
    get leading() { return event('get leading', choose); },
    get name() { return event('get name', 'author'); },
    get data() { return event('get data', caption === 'absent' ? undefined : {
      get title() { return event('get title', 'quote'); },
    }); },
    get brand() { return event('get brand', !choose); },
    get secondary() { return event('get secondary', second); },
    get align() { return event('get align', first); },
    consume(read) { events.push(['consume', read()]); },
  };
  const sink = {
    get send() { return event('get send', function (value) {
      events.push(['send receiver', this === sink]);
      return event('send', value);
    }); },
    get View() { return event('get View', function View(parent, props) {
      assert.equal(new.target, View);
      assert.equal(parent, choose);
      return event('construct View', props);
    }); },
    fail(error) { events.push(['catch', this === sink, error === sentinel, error.name]); return error; },
  };
  const previous = Object.getOwnPropertyDescriptor(Object.prototype, 'own');
  Object.defineProperty(Object.prototype, 'own', {configurable: true, set() { events.push('inherited setter'); }});
  try {
    const left = () => event('left', first);
    const right = () => event('right', second);
    let result;
    if (early === undefined) {
      result = run(sink, service, choose, left, right, mark, input);
    } else {
      const after = run(before => {
        if (early) result = before(sink, choose, left, right, mark, input);
      }, service);
      if (!early) result = after(sink, choose, left, right, mark, input);
    }
    events.push(['result', result === sentinel ? 'sentinel' : result instanceof Error ? result.name : describe(result)]);
  } catch (error) {
    events.push(['throw', error.name, error === sentinel]);
  } finally {
    if (previous) Object.defineProperty(Object.prototype, 'own', previous);
    else delete Object.prototype.own;
  }
  return events;
}

try {
  let cases = 0;
  const fixtures = new Map(Object.entries(variants).map(([name, details]) =>
    [name, `export function run(sink, service, choose, left, right, mark) {
      try {
        return sink.send({items: [{label: choose ? left() : right(), details: ${details}}]});
      } catch (error) {
        return sink.fail(error);
      }
    }`]));
  for (const [name, body] of Object.entries(checkedVariants)) {
    fixtures.set(name, `export function run(probe, initial) {
      const action = (sink, choose, left, right, mark, input) => {
        try { ${body} } catch (error) { return sink.fail(error); }
      };
      probe(action);
      let service = initial;
      return action;
    }`);
  }
  fixtures.set('initializedField', `export function run(sink, service, choose, left, right, mark, input) {
    const family = input.family ?? 'fallback';
    try {
      input.consume(() => family);
      return sink.send({
        size: input.size,
        style: service.wrap(input.style ?? ''),
        weight: service.wrap(input.weight ?? ''),
        family
      });
    } catch (error) { return sink.fail(error); }
  }`);
  for (const [name, body] of Object.entries(independentVariants)) {
    fixtures.set(name, `export function run(sink, service, choose, left, right, mark, input) { ${body} }`);
  }
  for (const [name, source] of fixtures) {
    const checked = Object.hasOwn(checkedVariants, name);
    const independent = Object.hasOwn(independentVariants, name);
    const expected = (await import('data:text/javascript,' + encodeURIComponent(source))).run;
    const input = join(root, name + '.js');
    writeFileSync(input, source);
    const apis = independent ? [18] : checked || name === 'initializedField' ? [12, 24] : [12];
    for (const api of apis) for (const optimization of [0, 2]) {
      const output = join(root, `${name}-API${api}-O${optimization}`);
      const abc = output + '.abc';
      execFileSync(compiler, ['--module', '--merge-abc', `--target-api-version=${api}`,
        `--opt-level=${optimization}`, `--output=${abc}`, input]);
      execFileSync(engine, [abc, output, '--value-source']);
      const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
      const record = manifest.records.find(entry => entry.source_status !== 2);
      assert.ok(record?.source_complete, `${name}/API${api}/O${optimization} ${JSON.stringify(record?.source_failure)}`);
      const actual = (await import(pathToFileURL(join(output, record.source)))).run;
      const faults = independent ? [null, 'get View', 'get missing', 'get leading', 'get name', 'get data',
        'get title', 'mark 0', 'get brand', 'get secondary', 'get align', 'construct View'] :
        name === 'selectedFields' || name === 'initializedField' ?
        [null, 'get send', 'get size', 'get spacing', 'get style', 'get weight', 'get family', 'get wrap', 'wrap', 'send'] :
        [null, 'get send', 'left', 'right', 'mark 0', 'mark 1', 'get wrap', 'wrap', 'send'];
      const captions = independent ? ['absent', 'present', 'short'] : [undefined];
      for (const early of checked ? [false, true] : [undefined]) for (const choose of [false, true])
        for (const caption of captions)
        for (const fault of faults) {
          assert.deepEqual(trace(actual, choose, fault, early, caption), trace(expected, choose, fault, early, caption),
            `${name}/API${api}/O${optimization}/${early}/${choose}/${caption}/${fault}`);
          cases++;
        }
    }
  }
  console.log(JSON.stringify({cases}));
} finally {
  rmSync(root, {recursive: true, force: true});
}
