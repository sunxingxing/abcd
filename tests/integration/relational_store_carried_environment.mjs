import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {createHash} from 'node:crypto';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const [engine, sample, build] = process.argv.slice(2);
const work = mkdtempSync(join(build, 'relational-store-'));

// Exercise the original version loop and its two callbacks, for an existing
// table, from the disassembled loop/header, SQL and exception sites.
async function original(store, db, empty, log, stringify) {
  await store.isTableExist(db, 'test');
  const plans = store.tableMap.get('test').upgradeTableSQLs;
  for (let version = 1; version <= 2; version++) {
    const list = plans.get(version);
    if (list && !empty(list)) for (const statement of list) {
      await db.executeSql(statement).then(() => {
        log('i', `[upgradeStore] executeSql succeed, table test, version ${version}`);
      }).catch(error => {
        log('e', `[upgradeStore] executeSql failed, table test, version ${version}, err is ${stringify(error)}`);
      });
    }
  }
  log('i', '[upgradeStore] upgrade table executeSql finish, table test');
}

async function trace(run, mode) {
  const events = [], callbacks = [];
  const failure = new Error(mode);
  const log = (level, message) => events.push([level, message]);
  const stringify = () => {
    events.push('stringify');
    if (mode === 'stringify') throw failure;
    return 'sql error';
  };
  const empty = () => { events.push('is-empty'); return false; };
  const iterable = version => ({[Symbol.iterator]() {
    events.push(['iterator', version]);
    let index = 0;
    return {
      next() { events.push('next'); return index++ ? {done: true} : {value: version, done: false}; },
      return() { events.push('close'); return {done: true}; },
    };
  }});
  const store = {
    tableMap: new Map([['test', {tableName: 'test', upgradeTableSQLs: {size: 2, get(version) {
      events.push(['lookup', version]);
      if (mode === 'lookup' && version === 2) throw failure;
      return iterable(version);
    }}}]]),
    async isTableExist() {
      events.push('exists');
      if (mode === 'exists') throw failure;
      return true;
    },
  };
  const db = {executeSql(statement) {
    events.push(['sql', statement]);
    if (mode === 'sync') throw failure;
    if (mode === 'reject' || mode === 'stringify') return Promise.reject(failure);
    if (mode === 'later') return {then(ok) { return {catch(error) {
      callbacks.push([ok, error]);
      return Promise.resolve();
    }}; }};
    return Promise.resolve();
  }};
  try {
    await run(store, db, empty, log, stringify);
    for (const [ok, error] of callbacks) { ok(); error(failure); }
  } catch (error) {
    assert.equal(error, failure);
    events.push('rethrow');
  }
  return events;
}

try {
  assert.equal(createHash('sha256').update(readFileSync(sample)).digest('hex'),
    'd801893c7c04f33f4985f3a0587a0a0aee40098c046084aaaf2635cbaf4375b4');
  const entity = 108578, method = 108838;
  const selection = join(work, 'entities.txt'), output = join(work, 'result');
  writeFileSync(selection, `${entity}\n`);
  execFileSync(engine, [sample, output, '--workers', '8', '--debug-artifacts', '--entities', selection]);
  const {records: [record]} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
  assert.equal(record.entity, entity);
  assert.equal(record.source_complete, true, JSON.stringify(record.source_failure));
  const file = join(output, record.source);
  execFileSync(process.execPath, ['--check', file]);
  const source = readFileSync(file);
  const positions = record.source.replace(/^sources\//, 'positions/').replace(/\.mjs$/, '.method-positions.json');
  const {positions: rows} = JSON.parse(readFileSync(join(output, positions), 'utf8'));
  const at = pc => {
    const locations = rows.filter(row => row.method === method && row.pc === pc && row.origin_kind === 'instruction');
    assert.equal(locations.length, 1, `PC ${pc}`);
    return locations[0];
  };
  const handler = at(2234), sql = at(599);
  assert.ok(handler.begin[0] < sql.begin[0] && sql.end[0] < handler.end[0]);
  assert.match(source.subarray(handler.begin[0], handler.end[0]).toString(), /catch \(([\w$]+)\) \{\s*throw \1;/);

  const text = source.toString();
  const recovered = /^  async upgradeStore\([\s\S]+?^  \}/m.exec(text)?.[0];
  assert.ok(recovered);
  const make = new Function('WalletSrvLog', 'JSONHelper', '$local1', '$local2', `return ({${recovered}}).upgradeStore;`);
  const run = (store, db, empty, log, stringify) => make({i: (_, value) => log('i', value),
    e: (_, value) => log('e', value)}, {stringify}, 'test', {isListEmpty: empty}).call(store, db, 0, 2);
  for (const mode of ['normal', 'exists', 'lookup', 'sync', 'reject', 'stringify', 'later']) {
    assert.deepEqual(await trace(run, mode), await trace(original, mode), mode);
  }
} finally {
  rmSync(work, {recursive: true, force: true});
}
