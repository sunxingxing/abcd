// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import {createRequire} from 'node:module';
import {execFileSync} from 'node:child_process';
import {mkdtempSync,readFileSync,rmSync} from 'node:fs';
import {join} from 'node:path';
import {tmpdir} from 'node:os';

const acorn=createRequire(import.meta.url)('internal/deps/acorn/acorn/dist/acorn');
assert.equal(acorn.version,'8.15.0');

async function factory(text) {
  acorn.parse(text, {sourceType:'module', ecmaVersion:'latest'});
  const {bind}=await import('data:text/javascript;base64,'+Buffer.from(text).toString('base64'));
  const callback=bind();
  assert.equal(acorn.parseExpressionAt(callback.toString(),0,{ecmaVersion:'latest'}).type,'ArrowFunctionExpression');
  return bind;
}

export async function verifyDispatch(folder, observe, count, mutate) {
  const [engine,root]=process.argv.slice(2);
  const fixtures=join(root,'tests/integration/fixtures',folder);
  const expected=observe(await factory(readFileSync(join(fixtures,'dispatch.js'),'utf8')));
  assert.equal(expected.length,count);
  const dir=mkdtempSync(join(tmpdir(),'abcd-dispatch-'));
  try {
    for (const level of [0,1]) for (const flags of [[],['--language-source']]) {
      const output=join(dir,'O'+level+'-'+flags.length);
      const input=join(fixtures,'dispatch-O'+level+'.abc');
      execFileSync(engine,[input,output,'--workers','8','--value-source',...flags]);
      const records=JSON.parse(readFileSync(join(output,'manifest.json'))).records.filter(r=>r.source_status!==2);
      assert.equal(records.length,1);
      assert.equal(records[0].source_complete,true,JSON.stringify(records[0].source_failure));
      const file=join(output,records[0].source);
      execFileSync(process.execPath,['--check',file]);
      const source=readFileSync(file,'utf8');
      assert.deepEqual(observe(await factory(source)),expected);
      const changed=mutate(source);
      assert.notEqual(changed,source);
      assert.notDeepEqual(observe(await factory(changed)),expected);
    }
  } finally {rmSync(dir,{recursive:true,force:true});}
}
