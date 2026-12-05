import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const [engine, compiler, build] = process.argv.slice(2);
const directory = mkdtempSync(join(build, 'abcd-phased-nested-literal-interval-'));
const field = 'cfg.resources.format({id: 17, params: []}.id, "" + cfg.type() + ":" + ' +
  '(cfg.primary?.title || cfg.secondary?.title) + "")';
const brand = `{icon: {id: 11, params: []}, name: cfg.resources.text({id: 9, params: []}.id),
  description: ${field}, qr: await cfg.qr()}`;
const fixtures = {
  field: `return await cfg.send({brand: ${brand}});`,
  nested: `return cfg.submit({first: cfg.first(), card: cfg.card.big({brand: ${brand},
    background: {opacity: false}}), last: cfg.last()});`,
  direct: 'return cfg.resources.format({id: 17, params: []}.id, cfg.primary?.title || cfg.secondary?.title);',
};

async function observe(run, primary, fault) {
  const events = [];
  const failure = {};
  const event = (name, result) => {
    events.push(name);
    if (name === fault) throw failure;
    return result;
  };
  const title = value => ({get title() { return event(`title ${value}`, value); }});
  let replacement = false;
  const resources = {
    get text() {
      return event('look up text', function (id) {
        assert.equal(this, resources);
        return event('text', `item ${id}`);
      });
    },
    get format() {
      const name = replacement ? 'replacement' : 'format';
      return event('look up format', function (id, label) {
        assert.equal(this, resources);
        return event(name, {id, label});
      });
    },
  };
  const card = {big(value) { assert.equal(this, card); return event('big', value); }};
  const cfg = {
    card,
    get resources() { return event('resources', resources); },
    get primary() {
      replacement = true;
      return event('primary', primary === null ? null : title(primary));
    },
    get secondary() { return event('secondary', title('fallback')); },
    type() { assert.equal(this, cfg); replacement = true; return event('type', 'image'); },
    async qr() { assert.equal(this, cfg); event('qr'); await Promise.resolve(); return event('resume', 'code'); },
    send(value) { assert.equal(this, cfg); return event('send', value); },
    first() { return event('first', 1); },
    last() { return event('last', 2); },
    submit(value) { assert.equal(this, cfg); return event('submit', value); },
  };
  try {
    const result = await run(cfg);
    return {events, result: JSON.stringify(result)};
  } catch (error) {
    assert.equal(error, failure);
    return {events, thrown: true};
  }
}

const load = async text => (await import(`data:text/javascript,${encodeURIComponent(text)}`)).run;

try {
  for (const [name, body] of Object.entries(fixtures)) {
    const text = `export async function run(cfg) { ${body} }`;
    const before = await load(text);
    const source = join(directory, `${name}.mjs`);
    const output = join(directory, name);
    const abc = `${output}.abc`;
    writeFileSync(source, text);
    execFileSync(compiler, ['--module', '--merge-abc', '--target-api-version=24', '--opt-level=2',
      `--output=${abc}`, source]);
    execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
    const {records} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
    const record = records.find(row => row.source_status !== 2);
    assert.ok(record?.source_complete, `${name} ${JSON.stringify(record?.source_failure)}`);
    const after = await load(readFileSync(join(output, record.source), 'utf8'));
    for (const primary of [null, '', 'chosen']) {
      for (const fault of ['', 'look up format', 'type', 'primary', 'secondary', 'format', 'qr', 'resume', 'big', 'last']) {
        assert.deepEqual(await observe(after, primary, fault), await observe(before, primary, fault),
          `${name}/${primary}/${fault}`);
      }
    }
  }
} finally {
  rmSync(directory, {recursive: true, force: true});
}
