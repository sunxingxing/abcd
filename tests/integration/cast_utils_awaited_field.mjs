import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {createHash} from 'node:crypto';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

const [engine, sample, build] = process.argv.slice(2);
const work = mkdtempSync(join(build, 'cast-utils-'));
const AsyncFunction = Object.getPrototypeOf(async function () {}).constructor;

function recoveredCall(entity, method, awaitShort, field, invoke, shortMethod) {
  const output = join(work, String(entity));
  const selection = join(work, 'entities.txt');
  writeFileSync(selection, `${entity}\n`);
  execFileSync(engine, [sample, output, '--workers', '8', '--debug-artifacts', '--entities', selection]);
  const {records: [record]} = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
  assert.equal(record.entity, entity);
  assert.equal(record.source_complete, true, JSON.stringify(record.source_failure));
  const source = readFileSync(join(output, record.source));
  const positions = record.source.replace(/^sources\//, 'positions/').replace(/\.ets$/, '.method-positions.json');
  const {positions: rows} = JSON.parse(readFileSync(join(output, positions), 'utf8'));
  const at = pc => {
    const sites = rows.filter(row => row.method === method && row.pc === pc && row.origin_kind === 'instruction');
    assert.equal(sites.length, 1, `method ${method}, PC ${pc}`);
    return sites[0];
  };
  const chunk = site => source.subarray(site.begin[0], site.end[0]).toString();
  const receiver = /^([\w$]+)\.push$/.exec(chunk(at(112)))?.[1];
  assert.ok(receiver);
  const select = at(261);
  const write = at(field);
  const call = at(invoke);
  assert.equal(call.begin[0], at(112).begin[0]);
  assert.ok(at(112).end[0] < write.begin[0] && write.begin[0] < select.begin[0]);
  assert.ok(select.begin[0] < at(awaitShort).begin[0] && at(awaitShort).end[0] < at(408).begin[0]);
  assert.ok(at(408).begin[0] < at(297).begin[0] && at(297).end[0] < at(408).end[0]);
  assert.equal(write.end[0], select.end[0]);
  assert.ok(write.end[0] < call.end[0]);
  assert.match(chunk(at(awaitShort)), new RegExp(`^await [\\w$]+\\.${shortMethod}\\(`));
  assert.match(chunk(at(408)), /^await [\w$]+\.j18\(/);
  assert.match(chunk(write), /^deviceIconName:/);

  const owner = chunk(at(297));
  const item = /\{deviceId: ([\w$]+)\.deviceId/.exec(chunk(call))?.[1];
  const saved = /^\(([\w$]+) = [\w$]+\.deviceSource, \(([\w$]+) = DeviceSource\.LOCAL,/.exec(chunk(select));
  const connected = /isConnected: ([\w$]+),/.exec(chunk(call))?.[1];
  const symbol = /selectedIconName: ([\w$]+) \?/.exec(chunk(call))?.[1];
  assert.ok(item && saved && connected && symbol);
  return new AsyncFunction(receiver, item, owner, '$arg2', connected, symbol, 'deviceInfo',
    'DeviceSource', 'AVCastPickerDeviceIconName', `let ${saved[1]}, ${saved[2]}; ${chunk(call)};`);
}

// Independent order from the original property read, own definitions, branch
// and call phases. The observable test starts at the saved push getter.
async function original(sink, item, owner, arg, connected, symbol, info, source, icons, shortMethod) {
  const push = sink.push;
  const fields = {};
  const define = (key, value) => Object.defineProperty(fields, key, {
    value, writable: true, enumerable: true, configurable: true,
  });
  define('deviceId', item.deviceId);
  define('deviceType', item.deviceType);
  define('deviceName', item.deviceName);
  define('deviceSubName', info.deviceType !== '2in1' ? item.deviceSubName : undefined);
  define('fromCall', info.deviceType !== '2in1' ? item.fromCall : false);
  if (item.deviceSource !== source.LOCAL || owner.n18(item)) {
    define('deviceIconName', shortMethod === 'i18' ? await owner.i18(item.deviceType) : await owner.l132(item));
  } else {
    define('deviceIconName', await owner.j18(item.deviceType, arg, item.deviceAddress,
      item.networkId, item.fromCall, item.dmDeviceType, item.iconId));
  }
  define('isConnected', connected);
  define('selectedIconName', symbol ? icons.SELECTED_ICON_SYMBOL : icons.SELECTED_ICON);
  define('deviceSource', item.deviceSource);
  define('networkId', item.networkId);
  define('supportedProtocols', item.supportedProtocols);
  define('highQualityParams', owner.n18(item) ? {iconLeft: 'HUAWEI', iconRight: 'HiPlay'} : undefined);
  Reflect.apply(push, sink, [fields]);
}

async function trace(call, local, checked, device, fault) {
  const events = [];
  const rejected = new Error(fault);
  function event(name) {
    events.push(name);
    if (name === fault) throw rejected;
  }
  const sink = {get push() {
    event('push');
    if (fault === 'noncallable') return 0;
    return function (fields) {
      events.push(['invoke', this === sink, Object.entries(fields), Object.getOwnPropertyDescriptors(fields)]);
    };
  }};
  const item = {};
  for (const name of ['deviceId', 'deviceType', 'deviceName', 'deviceSubName', 'fromCall',
    'deviceSource', 'deviceAddress', 'networkId', 'dmDeviceType', 'iconId', 'supportedProtocols']) {
    Object.defineProperty(item, name, {get() {
      event(name);
      return name === 'deviceSource' ? Number(local) : name;
    }});
  }
  const owner = {n18(input) { event('check'); assert.equal(input, item); return checked; }};
  for (const name of ['i18', 'l132', 'j18']) {
    Object.defineProperty(owner, name, {get() {
      event(`${name}-get`);
      return async function (...args) {
        events.push([name, this === owner, args.map(arg => arg === item ? 'item' : arg)]);
        await Promise.resolve();
        Object.defineProperty(sink, 'push', {value() { events.push('replacement'); }});
        event('resume');
        return name;
      };
    }});
  }
  if (fault === 'setter') Object.defineProperty(Object.prototype, 'deviceIconName', {
    configurable: true, set() { events.push('inherited-setter'); throw rejected; },
  });
  try {
    await call(sink, item, owner, 'arg', true, !local, {get deviceType() {
      event('device'); return device;
    }}, {get LOCAL() { event('local'); return 1; }}, {SELECTED_ICON_SYMBOL: 0, SELECTED_ICON: 1});
  } catch (error) {
    events.push(error === rejected ? 'same-error' : error.name);
  } finally {
    if (fault === 'setter') delete Object.prototype.deviceIconName;
  }
  return events;
}

try {
  assert.equal(createHash('sha256').update(readFileSync(sample)).digest('hex'),
    '814bccc446de9384689fa82fe9d96f9a015c0585b5652ee429beb7f1dd081eb9');
  for (const [entity, method, short, field, invoke, shortMethod] of [
    [148323, 148596, 463, 490, 614, 'i18'], [309149, 309397, 451, 478, 602, 'l132'],
  ]) {
    const recovered = recoveredCall(entity, method, short, field, invoke, shortMethod);
    const expected = (...args) => original(...args, shortMethod);
    for (const local of [false, true]) for (const checked of [false, true]) {
      for (const device of ['2in1', 'phone']) for (const fault of ['normal', 'push', 'deviceName',
        'check', `${shortMethod}-get`, 'j18-get', 'deviceAddress', 'resume', 'supportedProtocols',
        'noncallable', 'setter']) {
        assert.deepEqual(await trace(recovered, local, checked, device, fault),
          await trace(expected, local, checked, device, fault), `${entity} ${local} ${checked} ${device} ${fault}`);
      }
    }
  }
} finally {
  rmSync(work, {recursive: true, force: true});
}
