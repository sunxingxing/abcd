import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';
import vm from 'node:vm';

const [engine, compiler] = process.argv.slice(2);
const subclasses = {
  ordinary: 'read() { return library.entry; }',
  deferred: 'read() { return () => library.entry; }',
  calledClosure: 'read() { return (() => library.entry)(); }',
  nested: 'read() { class Child { lookup() { return library.entry; } } return new Child().lookup(); }',
  caught: 'read() { try { return library.entry; } catch (error) { return observe(error); } }',
  async: 'async read() { await before(); return library.entry; }',
  static: 'static read() { return library.entry; }',
  computed: '["read"]() { return library.entry; }',
};
const programs = Object.fromEntries(Object.entries(subclasses).map(([key, member]) =>
  [key, `var library; class Reader { ${member} }\n`]));
const guarded = 'let count = 0; class Reader extends before() { read() { return ++count; } } out = new Reader();';
const refused = {
  privateScope: ['class Reader { read() { return Reader; } }', 'ScriptScopeError', 9],
  userCatch: [`var out; try { ${guarded} } catch (error) { observe(error); }`, 'CleanupError', 1],
  userFinally: [`var out; try { ${guarded} } finally { observe(); }`, 'CleanupError', 4],
};

async function observe(text, name, fault) {
  const trace = [];
  const reports = [];
  const problem = new Error('host fault');
  const step = (site, value) => {
    trace.push(site);
    if (fault === site) throw problem;
    return value;
  };
  let version = 7;
  const env = vm.createContext({
    before: async () => step('before'),
    observe: error => { reports.push(error === problem ? 'host fault' : error.name); return -1; },
  });
  Object.defineProperty(env, 'library', {configurable: true, get() {
    return step('global', fault === 'nullish' ? undefined : {
      get entry() { return step('entry', version); },
    });
  }});
  new vm.Script(text).runInContext(env);
  const type = vm.runInContext('Reader', env);
  const reader = name === 'static' ? type : new type();
  const read = async () => {
    try {
      const result = await reader.read();
      if (typeof result !== 'function') return result;
      version += 10;
      return result();
    } catch (error) {
      return error === problem ? 'host fault' : error.name;
    }
  };
  const first = await read();
  version += 100;
  const second = await read();
  return {trace, reports, first, second};
}

const scratch = mkdtempSync(join(process.cwd(), 'abcd-script-class-globals-'));
let comparisons = 0;
try {
  for (const [name, source] of Object.entries({...programs,
    ...Object.fromEntries(Object.entries(refused).map(([key, [text]]) => [key, text]))})) {
    const input = join(scratch, `${name}.js`);
    writeFileSync(input, source);
    for (const api of [12, 18]) for (const opt of [0, 2]) {
      const label = `${name}-api${api}-O${opt}`;
      const out = join(scratch, label);
      execFileSync(compiler, ['--extension=js', `--target-api-version=${api}`,
        `--opt-level=${opt}`, `--output=${out}.abc`, input]);
      execFileSync(engine, [`${out}.abc`, out, '--debug-artifacts', '--workers', '1']);
      const manifest = JSON.parse(readFileSync(join(out, 'manifest.json'), 'utf8'));
      const [record] = manifest.records.filter(row => row.source_status !== 2);
      assert.equal(record.source_language, 'javascript-script', label);
      if (name in refused) {
        const [, kind, value] = refused[name];
        assert.equal(record.source_status, 3, label);
        const cause = (record.source_failure?.causes ?? record.source_causes).at(-1);
        assert.deepEqual(cause, {domain: `abcd::source::${kind}`, value}, label);
        continue;
      }
      assert.equal(record.source_complete, true, `${label}: ${JSON.stringify(record.source_failure)}`);
      const recovered = readFileSync(join(out, record.source), 'utf8');
      for (const fault of [undefined, 'before', 'global', 'entry', 'nullish']) {
        assert.deepEqual(await observe(recovered, name, fault), await observe(source, name, fault), `${label} ${fault}`);
        ++comparisons;
      }
    }
  }
  // A detached class may expose a wrapper's binding instead of the script's
  // live var. Catch, repeated access and deferred access all observe the read.
  const source = programs.ordinary;
  const snapped = source.replace('return library.entry;', 'return 7;');
  assert.notDeepEqual(await observe(snapped, 'ordinary'), await observe(source, 'ordinary'));
  assert.deepEqual((await observe(programs.caught, 'caught', 'entry')).reports, ['host fault', 'host fault']);
  console.log(`${comparisons} script class global comparisons`);
} finally {
  rmSync(scratch, {recursive: true, force: true});
}
