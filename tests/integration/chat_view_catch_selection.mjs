import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const [engine, sample, build] = process.argv.slice(2);
const directory = mkdtempSync(join(build, 'chat-view-catch-selection-'));
const entity = 11020785;
const method = 11022350;

function recover() {
  const ids = join(directory, 'entities.txt');
  const output = join(directory, 'record');
  writeFileSync(ids, `${entity}\n`);
  execFileSync(engine, [sample, output, '--workers', '8', '--debug-artifacts', '--entities', ids]);
  const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
  assert.equal(manifest.sha256, 'bde49e4513fc69460791758be353fea315acf669dcf798197b828078ba708c22');
  assert.equal(manifest.records.length, 1);
  const [record] = manifest.records;
  assert.equal(record.entity, entity);
  assert.equal(record.source_complete, true, JSON.stringify(record.source_failure));

  const file = join(output, record.source);
  execFileSync(process.execPath, ['--check', file]);
  const text = readFileSync(file);
  const {positions} = JSON.parse(readFileSync(join(output, record.method_positions), 'utf8'));
  const site = pc => {
    const rows = positions.filter(row => row.method === method && row.pc === pc && row.origin_kind === 'instruction');
    assert.equal(rows.length, 1, `PC ${pc}`);
    const {begin, end} = rows[0];
    return text.subarray(begin[0], end[0]).toString();
  };
  const first = site(789), second = site(822), third = site(858);
  // The optional lookup can carry its own catch save. The next two branches
  // each execute a standalone save before reading selectedChats.
  const names = /if \(!([\w$]+)\) \{\s*\1 = ([\w$]+)\?\.\[\(([\w$]+) = void 0, "text"\)\]/.exec(first);
  const fallback = /([\w$]+)\.selectedChats\[0\]\.thinkContent/.exec(second);
  assert.ok(names && fallback);
  const [, value, optional, slot] = names;
  const [, receiver] = fallback;
  assert.ok(second.indexOf(`${slot} = void 0`) < fallback.index && second.includes(`${slot} = void 0`));
  assert.match(third, /\.selectedChats\[0\]\.content/);
  assert.equal(site(828), '');
  assert.equal(site(864), '');

  return new Function('initial', optional, receiver, 'seed', 'token', `
    let ${value} = initial, ${slot} = seed;
    try {
      ${first}
      ${second}
      ${third}
      return { value: ${value}, saved: ${slot} };
    } catch (error) {
      if (error !== token) throw error;
      return { caught: true, saved: ${slot} };
    }
  `);
}

function expected(initial, optional, receiver, seed, token) {
  let saved = seed;
  let value = initial;
  try {
    if (!value && optional != null) {
      saved = undefined;
      value = optional.text;
    }
    if (!value) {
      saved = undefined;
      value = receiver.selectedChats[0].thinkContent;
    }
    if (!value) {
      saved = undefined;
      value = receiver.selectedChats[0].content;
    }
    return {value, saved};
  } catch (error) {
    if (error !== token) throw error;
    return {caught: true, saved};
  }
}

function observe(run, initial, optionalText, thinkContent, fault) {
  const events = [];
  const token = {};
  const read = (name, value) => {
    events.push(name);
    if (name === fault) throw token;
    return value;
  };
  const optional = optionalText === null ? null : {get text() { return read('text', optionalText); }};
  const data = {
    get thinkContent() { return read('thinkContent', thinkContent); },
    get content() { return read('content', 'fallback'); },
  };
  const receiver = {get selectedChats() { return read('selectedChats', [data]); }};
  return {result: run(initial, optional, receiver, 'previous catch value', token), events};
}

try {
  const actual = recover();
  let comparisons = 0;
  for (const initial of ['', 'initial']) for (const optional of [null, '', 'text']) {
    for (const think of ['', 'think']) for (const fault of [null, 'text', 'selectedChats', 'thinkContent', 'content']) {
      assert.deepEqual(observe(actual, initial, optional, think, fault),
        observe(expected, initial, optional, think, fault), `${initial}/${optional}/${think}/${fault}`);
      ++comparisons;
    }
  }
  console.log(JSON.stringify({comparisons}));
} finally {
  rmSync(directory, {recursive: true, force: true});
}
