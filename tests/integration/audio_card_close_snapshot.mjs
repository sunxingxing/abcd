import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const [engine, sample, build] = process.argv.slice(2);
const work = mkdtempSync(join(build, 'audio-card-close-snapshot-'));
const entity = 161274;
const method = 161599;

function recover() {
  const selection = join(work, 'selection.txt');
  const output = join(work, 'record');
  writeFileSync(selection, `${entity}\n`);
  execFileSync(engine, [sample, output, '--workers', '8', '--debug-artifacts', '--entities', selection]);
  const {records: [record]} = JSON.parse(readFileSync(join(output, 'manifest.json')));
  assert.equal(record.entity, entity);
  assert.equal(record.source_complete, true, JSON.stringify(record.source_failure));
  const path = join(output, record.source);
  execFileSync(process.execPath, ['--check', path]);
  const {positions} = JSON.parse(readFileSync(join(output, record.method_positions)));
  const position = pc => {
    const matches = positions.filter(row => row.method === method && row.pc === pc &&
      row.origin_kind === 'instruction');
    assert.equal(matches.length, 1, `PC ${pc}`);
    return matches[0];
  };
  const contains = (outer, inner) => outer.begin[0] <= inner.begin[0] && inner.end[0] <= outer.end[0];
  assert.ok(contains(position(919), position(943)));
  assert.ok(contains(position(946), position(943)));
  assert.ok(contains(position(969), position(965)));
  assert.ok(position(943).end[0] < position(965).begin[0]);
  assert.ok(contains(position(976), position(919)));

  const source = readFileSync(path, 'utf8');
  const body = /^  async i5\(\) \{\n([\s\S]*?)^  \}/m.exec(source);
  assert.ok(body, 'missing recovered method');
  const AsyncFunction = Object.getPrototypeOf(async function () {}).constructor;
  return new AsyncFunction('LogUtil', 'BaseUtil', 'dataShare', 'dataSharePredicates', 'JsonUtil',
    '$local2', '$local4', body[1]);
}

// Independent model of the relevant bytecode, with implicit cleanup implemented
// by native for-of. The harness below keeps method receivers and faults visible.
async function expected(LogUtil, BaseUtil, dataShare, predicates, JsonUtil, tag, uri) {
  let helper;
  try {
    LogUtil.info(tag, 'updateAllHandSetCards start ' + this.d5.size);
    helper = await dataShare.createDataShareHelper(BaseUtil.getContext(), uri, {isProxy: true});
    for (const entry of this.d5.entries()) {
      const item = this.e5.get(entry[1]);
      const where = new predicates.DataSharePredicates();
      where.equalTo('formId', entry[0]);
      const result = await helper.query(uri, where, ['formId']);
      new predicates.DataSharePredicates().equalTo('formId', entry[0]);
      const payload = {data: JsonUtil.parseToString(item)};
      item.formId = entry[0];
      const updated = await helper.update(uri, where,
        {formId: entry[0], mac: item.mac, data: JsonUtil.parseToString(item)});
      this.n5(item);
      if (updated > 0) {
        const values = [{key: uri, subscriberId: item.formId, data: JsonUtil.parseToString(payload)}];
        await helper.publish(values, 'com.huawei.hmos.ailifesvc');
      }
      result.close();
    }
  } catch (error) {
    LogUtil.error(tag, 'getAiLifeSignStatus failed ' + JsonUtil.parseToString(error));
  }
  helper?.close();
}

async function observe(run, fault, closing, updated) {
  const events = [];
  const failed = new Error('primary');
  const closeFailed = new Error('iterator close');
  const step = (name, value) => {
    events.push([name, value]);
    if (name === fault) throw failed;
  };
  let key;
  const item = {
    get formId() { step('subscriber', key); return key; },
    set formId(value) { step('set id', value); key = value; },
    get mac() { step('mac'); return 'mac'; },
  };
  const result = {close() { assert.equal(this, result); step('result close'); }};
  const helper = {
    query(uri, where, fields) {
      assert.equal(this, helper);
      step('query', [uri, where.id, fields]);
      return result;
    },
    update(uri, where, fields) {
      assert.equal(this, helper);
      step('update', [uri, where.id, fields]);
      return updated;
    },
    publish(values, caller) {
      assert.equal(this, helper);
      step('publish', [values, caller]);
    },
    close() { assert.equal(this, helper); step('helper close'); },
  };
  const iterator = {
    next() {
      assert.equal(this, iterator);
      step('next');
      return key === undefined ? {done: false, value: [23, 42]} : {done: true};
    },
    get return() {
      step('return read');
      if (closing === 'getter') throw closeFailed;
      return function () {
        assert.equal(this, iterator);
        step('return call');
        if (closing === 'call') throw closeFailed;
        return {};
      };
    },
  };
  const service = {d5: {size: 1, entries() {
    step('entries');
    return {[Symbol.iterator]() { return iterator; }};
  }}, e5: {get(index) { step('item', index); return item; }}, n5(value) { assert.equal(value, item); step('n5'); }};
  const log = {info(...args) { step('info', args); }, error(...args) { step('error', args); }};
  const context = {getContext() { return 17; }};
  const dataShare = {createDataShareHelper(...args) { step('helper open', args); return helper; }};
  const predicates = {DataSharePredicates: class {
    equalTo(name, id) { assert.equal(name, 'formId'); this.id = id; step('where', id); }
  }};
  const json = {parseToString(value) {
    if (value === item) { step('serialize item'); return 'item'; }
    if (value === failed || value === closeFailed) { step('caught', value.message); return value.message; }
    step('serialize payload', value.data);
    return 'payload';
  }};
  await run.call(service, log, context, dataShare, predicates, json, 'tag', 'uri');
  return events;
}

try {
  const recovered = recover();
  for (const fault of [null, 'query', 'mac', 'subscriber', 'serialize payload', 'publish', 'result close'])
    for (const closing of ['success', 'getter', 'call']) for (const updated of [0, 1])
      assert.deepEqual(await observe(recovered, fault, closing, updated),
        await observe(expected, fault, closing, updated), `${fault}/${closing}/${updated}`);
} finally {
  rmSync(work, {recursive: true, force: true});
}
