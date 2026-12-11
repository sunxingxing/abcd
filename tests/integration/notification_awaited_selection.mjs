import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';
import {pathToFileURL} from 'node:url';

const [engine, input, build, mode] = process.argv.slice(2);
const work = mkdtempSync(join(build, 'notification-awaited-selection-'));
const entity = 191756;
const method = 192530;

function recover() {
  const selection = join(work, 'selection.txt');
  const output = join(work, 'record');
  writeFileSync(selection, `${entity}\n`);
  execFileSync(engine, [input, output, '--workers', '8', '--debug-artifacts', '--entities', selection]);
  const {records: [record]} = JSON.parse(readFileSync(join(output, 'manifest.json')));
  assert.equal(record.entity, entity);
  assert.equal(record.source_complete, true, JSON.stringify(record.source_failure));
  assert.equal(record.host_operations, undefined);
  const path = join(output, record.source);
  execFileSync(process.execPath, ['--check', path]);
  const source = readFileSync(path);
  const {positions} = JSON.parse(readFileSync(join(output, record.method_positions)));
  const position = pc => {
    const matches = positions.filter(row => row.method === method && row.pc === pc &&
      row.origin_kind === 'instruction');
    assert.equal(matches.length, 1, `PC ${pc}`);
    return matches[0];
  };
  const call = position(1155);
  const member = position(1028);
  const wait = position(1092);
  const account = position(1080);
  assert.equal(member.begin[0], call.begin[0]);
  assert.ok(member.end[0] < wait.begin[0] && wait.end[0] < call.end[0]);
  assert.ok(wait.begin[0] < account.begin[0] && account.end[0] <= wait.end[0]);

  const expression = source.subarray(call.begin[0], call.end[0]).toString();
  const bindings = [...new Set(expression.match(/\b(?:arg|local|binding|value|result|update|error|exception|sentinel|key)\d+\b/g))];
  assert.equal(bindings.length, 2, expression);
  const AsyncFunction = Object.getPrototypeOf(async function () {}).constructor;
  return new AsyncFunction('WantAgentUtil', 'CommonUtil', 'AlarmServiceType', ...bindings,
    `return await ${expression};`);
}

async function compiled() {
  const source = join(work, 'run.mjs');
  const abc = join(work, 'run.abc');
  const output = join(work, 'compiled');
  writeFileSync(source, `export async function run(agents, checker, kinds, alarm, previous) {
    return await agents.getAlarmWantAgent(alarm && !(await checker.isCurrentAccountId(alarm?.accountId))
      ? alarm : previous, kinds.ToggleFullScreen);
  }`);
  execFileSync(input, ['--module', '--merge-abc', '--extension=js', '--target-api-version=13',
    '--opt-level=2', `--output=${abc}`, source]);
  execFileSync(engine, [abc, output, '--workers', '8', '--debug-artifacts']);
  const {records} = JSON.parse(readFileSync(join(output, 'manifest.json')));
  const record = records.find(row => row.planned_source === 'sources/run.mjs');
  assert.ok(record?.source_complete, JSON.stringify(record?.source_failure));
  const recovered = await import(pathToFileURL(join(output, record.source)));
  const original = await import(pathToFileURL(source));
  return [recovered.run, original.run];
}

async function expected(agents, checker, kinds, alarm, previous) {
  // The original member is fetched before the first test. The value of
  // its argument is selected after the optional account read and await.
  const call = agents.getAlarmWantAgent;
  let selected = previous;
  if (alarm && !(await checker.isCurrentAccountId(alarm.accountId))) selected = alarm;
  return await Reflect.apply(call, agents, [selected, kinds.ToggleFullScreen]);
}

async function observe(run, presence, current, fault) {
  const events = [];
  const failure = {fault};
  const step = (name, value) => {
    events.push([name, value]);
    if (name === fault) throw failure;
  };
  const previous = {};
  const alarm = {get accountId() {step('account'); return 13;}};
  const agents = {get getAlarmWantAgent() {
    step('get agent');
    return function (selected, kind) {
      assert.equal(this, agents);
      assert.equal(kind, 17);
      assert.ok(selected === alarm || selected === previous);
      step('call agent', selected === alarm ? 'alarm' : 'previous');
      return selected === alarm;
    };
  }};
  const checker = {get isCurrentAccountId() {
    step('get check');
    return async function (account) {
      assert.equal(this, checker);
      step('call check', account);
      await Promise.resolve();
      Object.defineProperty(agents, 'getAlarmWantAgent', {value() {
        throw new Error('agent member was read again after resume');
      }});
      step('resume check');
      return current;
    };
  }};
  const kinds = {get ToggleFullScreen() {step('type'); return 17;}};
  const value = {missing: undefined, null: null, false: false, present: alarm}[presence];
  try {
    return {events, result: await run(agents, checker, kinds, value, previous)};
  } catch (error) {
    if (error !== failure) throw error;
    return {events, fault};
  }
}

try {
  const runs = mode === '--compiled' ? await compiled() : [recover()];
  for (const alarm of ['missing', 'null', 'false', 'present'])
    for (const current of [false, true])
      for (const fault of [null, 'get agent', 'get check', 'account', 'call check', 'resume check', 'type', 'call agent']) {
        const events = await observe(expected, alarm, current, fault);
        for (const run of runs)
          assert.deepEqual(await observe(run, alarm, current, fault), events, `${alarm}/${current}/${fault}`);
      }
} finally {
  rmSync(work, {recursive: true, force: true});
}
