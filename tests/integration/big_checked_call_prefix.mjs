import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';

const entity = 8106942;
const disclosureEntity = 9068707;
const skinEntity = 11100798;
const monitorEntity = 12975714;
const monitorMethod = 12975983;
const sampleHash = 'd22cdea75382a934a3c6a8b80ba5c6d9910dc4d7814e55d305902d28721bb242';

function recover(engine, sample) {
  const root = mkdtempSync(join(tmpdir(), 'abcd-checked-call-'));
  try {
    const targets = join(root, 'entities');
    const output = join(root, 'output');
    const entities = [entity, disclosureEntity, skinEntity, monitorEntity];
    writeFileSync(targets, entities.join('\n') + '\n');
    execFileSync(engine, ['decompile', sample, '-o', output, '-j8', '--debug-artifacts', '--entities', targets],
      {timeout: 60_000});
    const manifest = JSON.parse(readFileSync(join(output, 'manifest.json'), 'utf8'));
    assert.equal(manifest.sha256, sampleHash);
    assert.deepEqual(manifest.records.map(record => record.entity), entities);
    const [record, disclosure, skin, monitor] = manifest.records;
    for (const item of manifest.records) {
      assert.equal(item.source_status, 0, JSON.stringify(item.source_failure));
      assert.equal(item.source_complete, true);
    }
    const spans = (item, method, pc) => {
      const source = readFileSync(join(output, item.source));
      const {positions} = JSON.parse(readFileSync(join(output, item.method_positions), 'utf8'));
      return positions.filter(span => span.method === method && span.pc === pc)
        .map(span => source.subarray(span.begin[0], span.end[0]).toString());
    };
    assert.ok(spans(disclosure, 9069115, 628).some(text => text.includes('.concat(') &&
      text.includes('this.disclosedSalt') && text.includes('.join(')));
    // The optional inner Reference may decline. Keep the existing argument
    // composition that supplies the original call and both arguments.
    assert.ok(spans(skin, 11102897, 168).some(text => text.includes('.setupAttributes(') &&
      text.includes('?.attributes') && text.includes('?.heightPx')));
    const {positions} = JSON.parse(readFileSync(join(output, monitor.method_positions), 'utf8'));
    // Cover both the forwarded nullish argument and the optional read followed
    // by a comparison. Both original calls must own emitted source.
    for (const pc of [376, 636])
      assert.ok(positions.some(span => span.method === monitorMethod && span.pc === pc && span.begin[0] < span.end[0]));
    const text = readFileSync(join(output, record.source), 'utf8');
    const first = text.indexOf('\n    static check(');
    const last = text.indexOf('\n    }\n', first + 1);
    assert.ok(first >= 0 && last > first);
    return text.slice(first, last + '\n    }'.length);
  } finally {
    rmSync(root, {recursive: true, force: true});
  }
}

const source = recover(process.argv[2], process.argv[3]);
const recovered = new Function('StringUtil', 'AdLogUtil', 'CdpUltimateManager', 'FloatViewManager',
  'Framework', 'AdvertisementService', 'ObjectPrinter', 'capture', 'initialized', `
    const _qf_09f92 = null;
    const $local20 = 'CheckAdInH5Trigger';
    const run = (class { ${source} }).check;
    if (!initialized) return run;
    let $local23 = capture;
    return run;
  `);

// The member is read at PC 339, before the reference to the class cell at
// PC 345/349. PC 387 converts only a non-nullish value, and PC 394 calls the
// original member and receiver. Every exception in this interval goes to 553.
function reference(StringUtil, AdLogUtil, CdpUltimateManager, FloatViewManager, Framework,
                   AdvertisementService, ObjectPrinter, capture, initialized) {
  function check(app, url) {
    if (!app || StringUtil.isEmpty(url)) {
      AdLogUtil.debug(0, 'CheckAdInH5Trigger', 'CheckAdInH5Trigger.check param == null');
      return;
    }
    if (CdpUltimateManager.instance().isCloseCdpAop()) {
      AdLogUtil.debug(0, 'CheckAdInH5Trigger', 'CdpUltimate.isCloseCdpAop : CheckAdInH5Trigger.check');
      return;
    }
    try {
      FloatViewManager.getInstance().checkShowingFloatViewByUrl(url);
      const params = app.getStartParams();
      if (params) {
        if (!StringUtil.isEmpty(params[declaration.CDP_H5_PARAM]?.toString())) {
          const value = params[declaration.CDP_H5_PARAM].toString();
          AdLogUtil.debug(0, 'CheckAdInH5Trigger', 'find h5Param:' + value);
        }
      }
      Framework.microApplicationContext.findService(AdvertisementService.name).then(service => {
        if (service) service.checkAndShowAdInH5('', '', url, '', app);
        else AdLogUtil.debug(0, 'CheckAdInH5Trigger', 'advertisementService == null');
      });
    } catch (error) {
      AdLogUtil.error(0, 'CheckAdInH5Trigger', 'CheckAdInH5Trigger: ' + ObjectPrinter.getErrorInfo(error));
    }
  }
  if (!initialized) return check;
  let declaration = capture;
  return check;
}

function trace(make, shape, failure, initialized, replace) {
  const events = [];
  const injected = Error('injected');
  function note(event) {
    events.push(event);
    if (event === failure) throw injected;
  }
  let version = 0;
  let reads = 0;
  const strings = {
    get isEmpty() {
      const slot = reads++;
      const observed = version;
      note(`read checker ${slot}`);
      return function(value) {
        assert.equal(this, strings);
        note(`checker ${slot} version ${observed} value ${value}`);
        return value == null || value === '';
      };
    },
  };
  const capture = {
    get CDP_H5_PARAM() {
      note('read key');
      if (replace) ++version;
      return 'param';
    },
  };
  const parameter = {
    get toString() {
      note('read conversion');
      return function() { assert.equal(this, parameter); note('convert'); return 'chosen'; };
    },
  };
  const params = {
    get param() {
      note('read parameter');
      return shape === 'null' ? null : shape === 'missing' ? undefined : parameter;
    },
  };
  const app = {
    getStartParams() { assert.equal(this, app); note('get params'); return shape === 'no params' ? null : params; },
  };
  const manager = {instance: () => ({isCloseCdpAop: () => shape === 'disabled'})};
  const views = {getInstance: () => ({checkShowingFloatViewByUrl: () => note('check float view')})};
  const logs = {
    debug(level, tag, message) {
      assert.equal(this, logs); assert.equal(level, 0); assert.equal(tag, 'CheckAdInH5Trigger');
      note('debug ' + message);
    },
    error(level, tag, message) {
      assert.equal(this, logs); assert.equal(level, 0); assert.equal(tag, 'CheckAdInH5Trigger');
      note('error ' + message);
    },
  };
  const printer = {getErrorInfo(error) {
    assert.equal(this, printer);
    note('print error');
    return error === injected ? 'injected' : error.name;
  }};
  const service = {checkAndShowAdInH5(...args) {
    assert.equal(this, service);
    assert.deepEqual(args, ['', '', 'page', '', app]);
    note('request ad');
  }};
  const framework = {microApplicationContext: {findService(name) {
    assert.equal(name, 'ad');
    note('find service');
    return {then(handler) { note('subscribe'); handler(shape === 'no service' ? null : service); }};
  }}};
  const check = make(strings, logs, manager, views, framework, {name: 'ad'}, printer, capture, initialized);
  try {
    check(shape === 'no app' ? null : app, 'page');
  } catch (error) {
    assert.equal(error, injected);
    events.push('propagate injected');
  }
  return events;
}

let count = 0;
for (const shape of ['value', 'missing', 'null', 'no params', 'disabled', 'no service', 'no app']) {
  for (const failure of [null, 'read checker 0', 'read checker 1', 'get params', 'read key', 'read parameter',
    'read conversion', 'convert', 'checker 1 version 0 value chosen', 'check float view', 'find service',
    'subscribe', 'request ad', 'print error']) {
    for (const initialized of [false, true]) {
      for (const replace of [false, true]) {
        const args = [shape, failure, initialized, replace];
        assert.deepEqual(trace(recovered, ...args), trace(reference, ...args), JSON.stringify(args));
        ++count;
      }
    }
  }
}
console.log('matched checked-call traces', count);
