import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';

const entities = [8068514, 8073008, 8108624, 8198150, 8303389, 13871583];
const sampleSha256 = 'd22cdea75382a934a3c6a8b80ba5c6d9910dc4d7814e55d305902d28721bb242';

function recoverRecords(engine, sample) {
  const directory = mkdtempSync(join(tmpdir(), 'abcd-close-state-'));
  try {
    const targets = join(directory, 'entities');
    const output = join(directory, 'output');
    writeFileSync(targets, entities.join('\n') + '\n');
    execFileSync(engine, [sample, output, '--value-source', '--entities', targets], {timeout: 60_000});
    const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
    assert.equal(manifest.sha256, sampleSha256);
    assert.deepEqual(manifest.records.map(record => record.entity), entities);
    return manifest.records.map(record => {
      assert.equal(record.source_status, 0, JSON.stringify(record.source_failure));
      assert.equal(record.source_complete, true);
      return readFileSync(join(output, record.source), 'utf8');
    });
  } finally {
    rmSync(directory, {recursive: true, force: true});
  }
}

function extractMethod(source, indent, signature) {
  const end = '\n' + indent + '}';
  const head = source.indexOf('\n' + indent + signature + '(');
  const tail = source.indexOf(end + '\n', head + 1);
  assert.ok(head >= 0 && tail > head, signature);
  return source.slice(head, tail + end.length);
}

const [source, integrator, float, behavior, service, recommendations] =
  recoverRecords(process.argv[2], process.argv[3]);
const method = extractMethod(source, '    ', 'static downgradeLottieToPic');
const actual = new Function('_qf_a5244', 'StringUtil', 'AdConstant', 'AdLogUtil', 'ObjectPrinter',
  `return (class { ${method} }).downgradeLottieToPic;`);

// The original instructions save the updated flag in r1 before pop (PC 360),
// before changing a row (PC 1628), and use r1 for the final logger (PC 1978).
function expected(hotfix, text, constants, log, printer) {
  return function(tag, space) {
    const patched = hotfix?.r('downgradeLottieToPic', null, tag, space);
    if (patched?.invoked) return patched.result;
    let changed = false;
    try {
      if (!space?.spaceObjectList || text.isEmpty(space.spaceCode)) return false;
      const list = space.spaceObjectList;
      while (list && list.length > 1) {
        changed = true;
        const row = list.pop();
        log.debug(0, tag, 'downgradeLottieToPic remove low adid: ' + row?.objectId + '');
      }
      for (const row of list) {
        if (!row?.bizExtInfo || !text.equals(constants.CONTENT_TYPE_LOTTIE, row.contentType)) continue;
        if (text.isEmpty(row?.bizExtInfo?.get(constants.BIZEXTINFO_KEY_LOTTIE_DEFAULT_RES))) continue;
        changed = true;
        row.contentType = constants.CONTENT_TYPE_PIC;
        row.hrefUrl = row.bizExtInfo.get(constants.BIZEXTINFO_KEY_LOTTIE_DEFAULT_RES);
      }
      log.debug(0, tag, 'downgradeLottieToPic: ' + space.spaceCode + ' ' + changed);
    } catch (error) {
      log.error(0, tag, 'downgradeLottieToPic error: ' + printer.getErrorInfo(error) + '');
    }
    return changed;
  };
}

function trace(factory, shape, failure, closeFailure) {
  const events = [];
  const bodyError = Error('body');
  const closingError = Error('closing');
  const tag = {};
  function note(event) {
    events.push(event);
    if (event === failure) throw bodyError;
  }
  const constants = {
    get CONTENT_TYPE_LOTTIE() { note('lottie'); return 'lottie'; },
    get CONTENT_TYPE_PIC() { note('pic'); return 'pic'; },
    get BIZEXTINFO_KEY_LOTTIE_DEFAULT_RES() { note('key'); return 'url'; },
  };
  const text = {
    isEmpty(value) { assert.equal(this, text); note(`empty ${value}`); return value == null || value === ''; },
    equals(a, b) { assert.equal(this, text); note('equals'); return a === b; },
  };
  function item(initial, value, id) {
    let type = initial;
    const info = {
      get get() {
        note(`get member ${id}`);
        return function(key) {
          assert.equal(this, info);
          assert.equal(key, 'url');
          note(`get ${id}`);
          return value;
        };
      },
    };
    return {
      get bizExtInfo() { note(`info ${id}`); return info; },
      get objectId() { note(`id ${id}`); return id; },
      get contentType() { note(`type ${id}`); return type; },
      set contentType(next) { note(`set type ${id}`); type = next; },
      set hrefUrl(next) { events.push(`url ${id} ${next}`); note(`set url ${id}`); },
    };
  }
  const shapes = {
    empty: [],
    hotfix: [],
    missing: [null],
    skip: [item('image', 'asset', 'a')],
    'no url': [item('lottie', '', 'a')],
    two: [item('lottie', 'asset', 'a'), item('lottie', 'asset', 'b')],
  };
  const entries = shapes[shape] ?? [item('lottie', 'asset', 'a')];
  const list = {
    get length() { note('length'); return shape === 'pop' && entries.length ? 2 : 1; },
    get pop() {
      note('pop member');
      return function() { assert.equal(this, list); note('pop'); return entries.pop(); };
    },
    [Symbol.iterator]() {
      note('iterator');
      let pos = 0;
      const iterator = {
        get next() {
          note('next member');
          return function() {
            assert.equal(this, iterator);
            const i = pos++;
            note(`next ${i}`);
            return {
              get done() { note(`done ${i}`); return i >= entries.length; },
              get value() { note(`value ${i}`); return entries[i]; },
            };
          };
        },
        get return() {
          events.push('return member');
          if (closeFailure === 'lookup') throw closingError;
          return function() {
            assert.equal(this, iterator);
            events.push('return');
            if (closeFailure === 'call') throw closingError;
            return {};
          };
        },
      };
      return iterator;
    },
  };
  const space = shape === 'null' ? null : {
    get spaceObjectList() { note('list'); return list; },
    get spaceCode() { note('code'); return 'space'; },
  };
  let messages = 0;
  const log = {
    get debug() {
      note(`debug member ${messages}`);
      return function(level, sender, message) {
        assert.equal(this, log);
        assert.equal(level, 0);
        assert.equal(sender, tag);
        note(`debug ${messages++}`);
        events.push(message);
      };
    },
    error(level, sender, message) {
      assert.equal(this, log);
      assert.equal(level, 0);
      assert.equal(sender, tag);
      events.push(message);
    },
  };
  const printer = {
    getErrorInfo(error) {
      assert.equal(this, printer);
      assert.ok(error === bodyError || error === closingError);
      return error.message;
    },
  };
  const hotfix = shape === 'hotfix' ? {
    r(name, receiver, sender, argument) {
      assert.equal(name, 'downgradeLottieToPic');
      assert.equal(receiver, null);
      assert.equal(sender, tag);
      assert.equal(argument, space);
      note('hotfix');
      return {invoked: true, result: 'patched'};
    },
  } : null;
  const result = factory(hotfix, text, constants, log, printer)(tag, space);
  return {result, events};
}

const failures = [undefined, 'code', 'pop', 'id a', 'iterator', 'next member', 'next 0', 'next 1',
  'done 0', 'value 0', 'info a', 'lottie', 'key', 'get member a', 'get a', 'type a', 'equals', 'pic',
  'set type a', 'set url a', 'debug member 0', 'debug 0'];
const mismatches = [];
let count = 0;
for (const shape of ['empty', 'hotfix', 'null', 'missing', 'skip', 'no url', 'one', 'two', 'pop']) {
  for (const failure of failures) {
    for (const closeFailure of [undefined, 'lookup', 'call']) {
      const recovered = trace(actual, shape, failure, closeFailure);
      const reference = trace(expected, shape, failure, closeFailure);
      try {
        assert.deepEqual(recovered, reference);
      } catch {
        mismatches.push({shape, failure, closeFailure, recovered, reference});
      }
      ++count;
    }
  }
}
console.log(JSON.stringify({count, mismatches: mismatches.length, examples: mismatches.slice(0, 8)}, null, 2));
assert.equal(mismatches.length, 0);

const find = extractMethod(integrator, '    ', 'findAdBizId');
const match = extractMethod(integrator, '  ', 'matchSubKeys');
const tracker = new Function('_qf_9f43c', '$local54', '$local58', 'AdLogUtil', 'JsonUtils',
  `return (class { ${find} ${match} }).prototype;`);

function keys(events, values, close) {
  return {
    [Symbol.iterator]() {
      let index = 0;
      const iterator = {
        next() {
          assert.equal(this, iterator);
          const done = index === values.length;
          events.push(done ? 'done' : 'next ' + values[index]);
          return done ? {done} : {done, value: values[index++]};
        },
        get return() {
          events.push('get return');
          if (close !== 'call') return close === 'missing' ? undefined : null;
          return function() { assert.equal(this, iterator); events.push('call return'); return {}; };
        },
      };
      return iterator;
    },
  };
}

for (const close of ['missing', 'nullish', 'call']) {
  const events = [];
  const log = {
    debug(level, tag, message) {
      assert.equal(this, log);
      assert.equal(level, 0);
      assert.equal(tag, 'tracker');
      assert.match(message, /biz:chosen$/);
      events.push('debug');
    },
    error(level, tag, message) {
      assert.equal(this, log);
      assert.equal(level, 0);
      assert.equal(tag, 'tracker');
      assert.match(message, /error valueStr: broken$|^matchSubKeys error$/);
      events.push('error');
    },
  };
  const iterable = keys(events, ['absent', 'broken', 'good', 'unreached'], close);
  const json = {
    parseJsonToMap(value) {
      assert.equal(this, json);
      events.push('parse ' + value);
      if (value === 'broken') throw new SyntaxError(value);
      return value === 'good';
    },
  };
  const prototype = tracker(null, 'tracker', {KEY_ADX_BIZ_ID: 'biz', INNER_KEYS: iterable}, log, json);
  const data = {
    size: 3,
    get(key) {
      assert.equal(this, data);
      events.push('get ' + key);
      return {biz: 'original', broken: 'broken', good: '{"biz":"chosen"}'}[key];
    },
  };
  const suffix = close === 'call' ? ['get return', 'call return'] : ['get return'];
  assert.equal(prototype.findAdBizId(data, 'probe'), 'chosen');
  assert.deepEqual(events, ['get biz', 'next absent', 'get absent', 'next broken', 'get broken',
    'error', 'next good', 'get good', 'debug', ...suffix]);

  events.length = 0;
  const receiver = {subKeys: iterable, matchKeys(value) {
    assert.equal(this, receiver);
    events.push('match ' + value);
    return value;
  }};
  data.get = function(key) { assert.equal(this, data); events.push('get ' + key); return key; };
  data.has = function(key) { assert.equal(this, data); events.push('has ' + key); return key !== 'absent'; };
  assert.equal(prototype.matchSubKeys.call(receiver, data), true);
  assert.deepEqual(events, ['next absent', 'get absent', 'parse absent', 'has absent', 'next broken',
    'get broken', 'parse broken', 'error', 'next good', 'get good', 'parse good', 'has good', 'match true', ...suffix]);
}

// The original matched-key paths both close the inner iterator before the
// outer iterator advances. Preserve the result on the path that skips the
// member call, and propagate the original abrupt completion through close.
const floatMethod = extractMethod(float, '    ', 'showOrHideFloatViewByTabId');
const floatView = new Function('_qf_1b7d3', 'StringUtil', 'AdDBCacheSingleton',
  `return (class { ${floatMethod} }).prototype.showOrHideFloatViewByTabId;`);
const compareError = Error('compare');
const closeError = Error('close');

function floatTrace(rows, expectedEvents, expectedResult, expectedError) {
  const events = [];
  let row = 0;
  const receiver = {
    showingFloatViews: {entries() { return {next() {
      const index = row++;
      const input = rows[index];
      events.push(`outer ${index}`);
      if (!input) return {done: true};
      const keys = {[Symbol.iterator]() {
        events.push(`iterator ${index}`);
        let pos = 0;
        return {
          next() { events.push(`next ${index} ${pos}`); return {
            done: pos >= input.keys.length, value: input.keys[pos++],
          }; },
          get return() {
            events.push(`lookup ${index}`);
            if (input.close === 'lookup') throw closeError;
            return () => {
              events.push(`close ${index}`);
              if (input.close === 'call') throw closeError;
              return {};
            };
          },
        };
      }};
      const info = {index, spaceInfo: {harmonyOsViewId: {
        indexOf(split) { assert.equal(split, '|'); return 1; },
        split(split) {
          assert.equal(split, '|');
          return ['prefix', {split(separator) { assert.equal(separator, ','); return keys; }}];
        },
      }}};
      return {done: false, value: [index, info]};
    }}; }},
    showOrHideFloatViewWithInfo(first, second, info, visible) {
      assert.equal(this, receiver);
      assert.deepEqual([first, second, visible], [1, 2, true]);
      events.push(`apply ${info.index}`);
      return rows[info.index].result;
    },
  };
  const text = {
    isEmpty: value => value == null || value === '',
    equals(wanted, key) {
      if (key === 'throw') throw compareError;
      return wanted === key;
    },
  };
  const run = () => floatView(null, text, {SPLIT: '|'}).call(receiver, 1, 2, 'target', true);
  if (expectedError) assert.throws(run, error => error === expectedError);
  else assert.equal(run(), expectedResult);
  assert.deepEqual(events, expectedEvents);
}
floatTrace([{keys: ['none']}, {keys: ['target'], result: false}, {keys: ['*'], result: true}],
  ['outer 0', 'iterator 0', 'next 0 0', 'next 0 1',
    'outer 1', 'iterator 1', 'next 1 0', 'apply 1', 'lookup 1', 'close 1',
    'outer 2', 'iterator 2', 'next 2 0', 'lookup 2', 'close 2', 'outer 3'], false);
floatTrace([{keys: ['target'], result: true}, {keys: ['*'], result: 'updated'}],
  ['outer 0', 'iterator 0', 'next 0 0', 'apply 0', 'lookup 0', 'close 0',
    'outer 1', 'iterator 1', 'next 1 0', 'apply 1', 'lookup 1', 'close 1', 'outer 2'], 'updated');
floatTrace([{keys: ['target'], result: false}, {keys: ['*'], close: 'lookup'}],
  ['outer 0', 'iterator 0', 'next 0 0', 'apply 0', 'lookup 0', 'close 0',
    'outer 1', 'iterator 1', 'next 1 0', 'lookup 1'], undefined, closeError);
floatTrace([{keys: ['throw'], close: 'call'}],
  ['outer 0', 'iterator 0', 'next 0 0', 'lookup 0', 'close 0'], undefined, compareError);

// In the original record, a matched row is saved immediately before
// IteratorClose. Earlier body failures leave the catch value unset.
const behaviorMethod = extractMethod(behavior, '    ', 'recordIfNeedInner');
const behaviorRecord = new Function('_qf_b7cb5', 'AdLogUtil', '$local13', 'LandingSpaceManager',
  `return (class { ${behaviorMethod} }).prototype.recordIfNeedInner;`);

function behaviorTrace(match, bodyFailure, closeFailure) {
  const events = [];
  const bodyError = Error('body');
  const closingError = Error('closing');
  const value = {
    toString() { return 'id'; },
    get toUpperCase() {
      events.push('lookup member');
      if (bodyFailure === 'lookup') throw bodyError;
      return function() {
        assert.equal(this, value);
        events.push('call member');
        if (bodyFailure === 'call') throw bodyError;
        return match ? 'ID' : 'OTHER';
      };
    },
  };
  const row = {get objectId() { events.push('objectId'); return value; }};
  const space = {spaceObjectList: {
    [Symbol.iterator]() {
      let progressed = false;
      const iterator = {
        next() {
          assert.equal(this, iterator);
          events.push('next');
          if (progressed) return {done: true};
          progressed = true;
          return {done: false, value: row};
        },
        get return() {
          events.push('lookup return');
          if (closeFailure === 'lookup') throw closingError;
          return function() {
            assert.equal(this, iterator);
            events.push('call return');
            if (closeFailure === 'call') throw closingError;
            return {};
          };
        },
      };
      return iterator;
    },
  }};
  const log = {
    debug() { events.push('debug'); },
    error(level, tag, text) {
      assert.equal(level, 0);
      events.push(text.endsWith(String(bodyError)) ? 'body error' :
        text.endsWith(String(closingError)) ? 'close error' : text);
    },
  };
  const manager = {recordIfNeeded(input, selected) {
    assert.equal(input, space);
    assert.equal(selected, row);
    events.push('record');
  }};
  behaviorRecord(null, log, 'tag', manager).call({}, space, 'id');
  return events;
}

const checkedMember = ['next', 'objectId', 'debug', 'objectId', 'lookup member', 'call member'];
assert.deepEqual(behaviorTrace(false), [...checkedMember, 'next']);
assert.deepEqual(behaviorTrace(true), [...checkedMember, 'lookup return', 'call return', 'record']);
assert.deepEqual(behaviorTrace(true, undefined, 'lookup'),
  [...checkedMember, 'lookup return', 'close error', 'record']);
assert.deepEqual(behaviorTrace(true, undefined, 'call'),
  [...checkedMember, 'lookup return', 'call return', 'close error', 'record']);
assert.deepEqual(behaviorTrace(true, 'lookup', 'call'),
  [...checkedMember.slice(0, -1), 'lookup return', 'call return', 'body error']);
assert.deepEqual(behaviorTrace(true, 'call', 'lookup'),
  [...checkedMember, 'lookup return', 'body error']);

// The member lookup precedes allocation of the options, and construction
// completes before the call and await. This observable order matters when
// nested argument intervals need to remain materialized.
const dialogMethod = extractMethod(service, '    ', 'async showGuideDialog');
const dialogFactory = new Function('_qf_b32ec', 'wrapBuilder', '$local12', '$local13', 'AOFConfigCenter',
  'AUPanelManager', 'CustomPanelBuildConfig', `return (class { ${dialogMethod} }).prototype.showGuideDialog;`);

async function dialogTrace(alternate, fault) {
  const trace = [];
  const failure = new Error('dialog failure');
  const note = event => { trace.push(event); if (event === fault) throw failure; };
  const old = {close() { note('close'); }};
  const receiver = {guideDialog: old, guideCallBack: () => {}};
  const fresh = {};
  const config = {getInstance() { return this; }, getBoolean() { note('config'); return alternate; }};
  class Builder {
    constructor(callback, args) {
      note('construct');
      assert.equal(callback, alternate ? 'alternate' : 'default');
      assert.deepEqual(args, {appId: 'app', title: 'title', desc: 'text', confirmBtnText: 'ok'});
    }
  }
  const panels = {get showCustom() {
    note('lookup');
    return async function (options) {
      assert.equal(this, panels);
      assert.deepEqual(options.style, {cornerRadius: 20});
      assert.ok(options.builder instanceof Builder);
      note('call');
      await Promise.resolve();
      note('resume');
      return fresh;
    };
  }};
  const run = dialogFactory(null, callback => { note(`wrap:${callback}`); return callback; },
    'default', 'alternate', config, panels, Builder);
  const expected = ['close', 'wrap:default', 'config', ...(alternate ? ['wrap:alternate'] : []),
    'lookup', 'construct', 'call', 'resume'];
  const execution = run.call(receiver, 'app', 'title', 'text', null, 'ok');
  if (fault) await assert.rejects(execution, error => error === failure);
  else await execution;
  assert.equal(receiver.guideDialog, fault ? old : fresh);
  assert.equal(receiver.guideCallBack, null);
  assert.deepEqual(trace, fault ? expected.slice(0, expected.indexOf(fault) + 1) : expected);
}

for (const alternate of [false, true]) for (const fault of [undefined, 'lookup', 'construct', 'call', 'resume'])
  await dialogTrace(alternate, fault);

const updateMethod = extractMethod(recommendations, '  ', 'async updateRecommendationList');
const updateFactory = new Function('_qf_44ece', 'SocialLogger', 'BundleConstant',
  'SocialContactAccountStoreManager', 'SocialExposeConstants', 'DBOperationType',
  `return (class { ${updateMethod} }).prototype.updateRecommendationList;`);

// This method has two distinct iterator protocols and a shared private
// exception phi. A failure in one pass closes only the iterator for that pass.
for (const failure of [undefined, 'first', 'second']) for (const close of ['ok', 'lookup', 'call']) {
  const seen = [];
  const bodyError = Error('body');
  let pass = 0;
  const item = {userId: 'one', requestType: 0};
  const items = {[Symbol.iterator]() {
    const current = ++pass;
    let next = 0;
    return {
      next() {
        seen.push(`next ${current}`);
        if (next++) return {done: true};
        return {done: false, value: current === 1 && failure === 'first'
          ? {get userId() { throw bodyError; }} : item};
      },
      get return() {
        seen.push(`lookup return ${current}`);
        if (close === 'lookup') throw Error('lookup');
        return function() {
          seen.push(`call return ${current}`);
          if (close === 'call') throw Error('call');
          return {};
        };
      },
    };
  }};
  const logger = {info(_tag, text) { seen.push(text.split(' ').at(-1)); }};
  class Accounts {
    async queryExistingAccounts(ids) {
      assert.deepEqual(ids, ['one']);
      seen.push('accounts');
      return new Map();
    }
  }
  const receiver = {
    async queryIdAsync(id) {
      assert.equal(id, 'one');
      seen.push('query');
      if (failure === 'second') throw bodyError;
    },
    async insertOrUpdateSqlAsync(entry, flag) {
      assert.equal(entry, item);
      assert.equal(flag, false);
      seen.push('insert');
    },
    async updateRecentForNewFriend(input) {
      assert.equal(input, items);
      seen.push('recent');
    },
  };
  const notifications = {SOCIAL_NOTIFICATION_SERVICE: {sendEmitterEvent() { seen.push('notify'); }}};
  const run = updateFactory(null, logger, {}, Accounts, notifications, {update: 'update'});
  const promise = run.call(receiver, items);
  const prefix = ['start', 'next 1'];
  if (failure !== 'first') prefix.push('next 1', 'accounts', 'next 2', 'query');
  if (failure) {
    await assert.rejects(promise, error => error === bodyError);
    const owner = failure === 'first' ? 1 : 2;
    prefix.push(`lookup return ${owner}`);
    if (close !== 'lookup') prefix.push(`call return ${owner}`);
  } else {
    await promise;
    prefix.push('insert', 'next 2', 'recent', 'notify', 'end');
  }
  assert.deepEqual(seen, prefix, `${failure}/${close}`);
}
