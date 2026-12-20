// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {execFileSync, spawnSync} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';

const [tool, compiler] = process.argv.slice(2);
const root = mkdtempSync(join(tmpdir(), 'retained-paths-'));
const load = source => import('data:text/javascript,' + encodeURIComponent(source));
function recover(source, level, label, status = 0, api = 18) {
  const extension = api === 9 ? 'js' : 'ts';
  const input = join(root, label + '.' + extension);
  const out = join(root, label + level);
  const abc = out + '.abc';
  writeFileSync(input, source);
  const options = ['--module', '--merge-abc', '--extension=' + extension, '--target-api-version=' + api, '--opt-level=' + level];
  execFileSync(compiler, [...options, '--output=' + abc, input]);
  const result = spawnSync(tool, ['d', abc, '-o', out, '--debug-artifacts'], {encoding:'utf8'});
  assert.ifError(result.error);
  const record = JSON.parse(readFileSync(join(out, 'manifest.json'))).records.find(r => r.source_status !== 2);
  assert.equal(record.source_status, status, label + level + JSON.stringify(record.source_failure));
  if (status === 3) return;
  const emitted = join(out, record.source ?? record.approximate_source);
  execFileSync(compiler, [...options, '--output=' + out + '.rebuilt.abc', emitted]);
  return readFileSync(emitted, 'utf8');
}

const classes = `
  class Seed { constructor() { "use sendable"; } }
  class Holder { constructor() { "use sendable"; this.item = new Seed(); } }
  export const get = () => new Holder();`;
const loop = `
  import {pool} from "./store";
  export function task(limit,save) {
    return async function work(key) {
      const outer = pool.acquire(key);
      try {
        for (const item of [{n:1},{n:2},{n:3}]) {
          const a = await outer.open({n:item.n});
          const b = pool.create();
          try {
            const result = await b.read(a,{k:item.n});
            if (result.size <= limit) { save(key,result); return; }
          } catch (e) { pool.report(e); }
          finally { a.close(); await b.close(); }
        }
        throw Error("missing"+limit);
      } catch (e) { throw e; }
      finally { outer.close(); }
    };
  }`;
async function observe(source, limit, failure) {
  const events = [];
  const pool = {
    acquire: () => ({
      open: async ({n}) => ({n, close: () => events.push('close',n)}),
      close: () => events.push('outer'),
    }),
    create: () => ({
      async read(a) {
        events.push('read',a.n);
        if (failure && a.n === 1) throw Error('read');
        return {size:4-a.n};
      },
      async close() { await Promise.resolve(); events.push('settled'); },
    }),
    report: e => events.push(e.message),
  };
  const {task,set} = await load(source.replace(/(?:import [^;]+;\s*)+/, 'export let pool; export function set(x){pool=x}'));
  set(pool);
  try { await task(limit, (key,r) => events.push(key,r.size))('saved'); }
  catch (e) { events.push(e.message); }
  return events;
}
const nested = `
  import {draw as d, widget as w} from "./ui";
  export function render(p,flag) {
    return () => {
      const show = p?.show || flag;
      const v = p?.x?.a || p?.x?.b;
      try {
        return d(w,{content:d(w,{a:p.a,items:[
          d(w,{items:[
            d(w,{items:[d(w,{id:v,key:p.a}),d(w,{g:()=>p.call()}),p?.a || p?.b?.c ? d(w,{key:p.c}):null,p?.b]}),
            d(w,{items:[d(w,{items:[p?.a?.b,p?.x?.s]}),d(w,{items:[p?.b,p?.c?.s,p.ok&&d(w,{id:p?.d?.e})]})]})
          ]}),
          show&&d(w,{id:p.x}),
          show&&d(w,{items:[p?.e,p.f?d():w()]}),
          p?.type==="k" && p?.target?.kind==="v" && d(w,{id:p.x})
        ]})});
      } catch(e) { return null; }
    };
  }`;
async function draw(source, enabled, fail) {
  const mod = await load(source.replace(/(?:import [^;]+;\s*)+/, `
    export const events = [];
    function d(_,v) { events.push(JSON.stringify(v)); if (events.length === ${fail}) throw Error(); return v; }
    function w() { events.push('w'); return 1; }`));
  mod.events.length = 0;
  const result = mod.render({a:1, ok:enabled, type:'k', target:{kind:'v'}, f:!enabled}, enabled)();
  return [JSON.stringify(result), ...mod.events];
}
try {
  for (const level of [0,1,2]) {
    for (const [label, tail] of [
      ['namespace', 'namespace Seed { export const version=4; }'],
      ['explicit', '(x=>x.version=4)(Seed || (Seed={}));'],
    ]) {
      const m = await load(recover(classes + tail,level,label));
      assert.equal(m.get().item.constructor.version,4);
    }
    recover(classes + 'export function swap(x){Seed=x;}',level,'foreign',3);
    for (const extra of [false, true]) {
      const source = `
        class Gauge {
          #count = 2;
          ${extra ? 'static #step = 5; static total = 1; static { this.total++; } item = 5; contains(obj) { return #count in obj; }' : ''}
          #plus(x) { return this.#count + x; }
          get level() { return this.#count; }
          set level(n) { this.#count = n; }
          advance() { return this.#plus(${extra ? 'Gauge.#step' : '4'}); }
        }
        export function create() { return new Gauge(); }`;
      const original = await load(source);
      const actual = await load(recover(source, level, 'private' + extra));
      for (const value of [0, 8, -2]) {
        const a = original.create(), b = actual.create();
        a.level = b.level = value;
        if (extra) {
          assert.deepEqual([b.constructor.total, b.item, b.contains(b), b.contains(a)], [2, 5, true, false]);
        }
        assert.deepEqual([b.level,b.advance()], [a.level,a.advance()]);
        assert.throws(() => b.advance.call({}), TypeError);
      }
      const direct = `export function maker() {
        class Base { size() { return 3; } }
        class Bag ${extra ? 'extends Base' : ''} {
          [maker]() { return ${extra ? '(() => super.size())() + 4' : '7'}; }
        }
        return new Bag();
      }`;
      const emitted = recover(direct, level, 'direct' + extra, 5, 9);
      assert.match(emitted, /APPROXIMATE/);
      for (const mod of [await load(direct), await load(emitted)]) {
        const key = Symbol('method');
        mod.maker[Symbol.toPrimitive] = () => key;
        assert.equal(mod.maker()[key](), 7);
      }
    }
    const recovered = recover(loop,level,'loop',5);
    for (const limit of [0,2,3]) for (const failure of [false,true])
      assert.deepEqual(await observe(recovered,limit,failure),await observe(loop,limit,failure));
    const array = recover(nested,level,'nested');
    for (const enabled of [false,true]) for (const fail of [0,2,8])
      assert.deepEqual(await draw(array,enabled,fail),await draw(nested,enabled,fail));
  }
} finally {
  rmSync(root,{recursive:true,force:true});
}
