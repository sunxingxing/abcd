import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';

const recordEntity = 8068514;
const sampleSha256 = 'd22cdea75382a934a3c6a8b80ba5c6d9910dc4d7814e55d305902d28721bb242';

function recoverRecord(engine, sample) {
  const directory = mkdtempSync(join(tmpdir(), 'abcd-close-state-'));
  try {
    const targets = join(directory, 'entities');
    const output = join(directory, 'output');
    writeFileSync(targets, String(recordEntity) + '\n');
    execFileSync(engine, [sample, output, '--value-source', '--entities', targets], {timeout: 60_000});
    const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
    assert.equal(manifest.sha256, sampleSha256);
    assert.equal(manifest.records.length, 1);
    const [record] = manifest.records;
    assert.equal(record.entity, recordEntity);
    assert.equal(record.source_status, 0, JSON.stringify(record.source_failure));
    assert.equal(record.source_complete, true);
    return readFileSync(join(output, record.source), 'utf8');
  } finally {
    rmSync(directory, {recursive: true, force: true});
  }
}

const source = recoverRecord(process.argv[2], process.argv[3]);
const head = source.indexOf('    static downgradeLottieToPic(');
const tail = source.indexOf('\n    }\n', head + 1);
assert.ok(head >= 0 && tail > head);
const method = source.slice(head, tail + '\n    }'.length);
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
