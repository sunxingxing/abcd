import assert from 'node:assert/strict';
import {spawnSync} from 'node:child_process';
import {existsSync,mkdtempSync,readFileSync,rmSync,writeFileSync} from 'node:fs';
import {join} from 'node:path';
import {tmpdir} from 'node:os';
const [semantic,structure,fixture,projects,compiler]=process.argv.slice(2);
const run=(tool,args)=>{
  const p=spawnSync(tool,args,{encoding:'utf8',timeout:120000,maxBuffer:32*1024*1024});
  assert.ifError(p.error);assert.equal(p.signal,null);return p;
};
const dir=mkdtempSync(join(tmpdir(),'abcd-print-budget-'));
try {
  const exportFile=(abc,out)=>{
    const p=run(structure,[abc,out,'--value-source','--language-source','--debug-artifacts','--workers','8']);
    assert.equal(p.status,0,p.stderr);
    return JSON.parse(readFileSync(join(out,'manifest.json'),'utf8'));
  };
  const output=join(dir,'fixture');const manifest=exportFile(fixture,output);
  let checked=0;
  for(const record of manifest.records.filter(r=>r.source_status===0)) {
    const metadata=JSON.parse(readFileSync(join(output,record.metadata),'utf8'));
    const entry=metadata.methods.find(m=>m.encoded_name==='func_main_0');assert.ok(entry);
    const p=run(semantic,[fixture,String(entry.entity),'--record-print-budget','--language-source']);
    assert.equal(p.status,0,p.stderr);const report=JSON.parse(p.stdout);
    assert.equal(report.count_complete,true);assert.equal(report.counted_bytes,readFileSync(join(output,record.source)).length);
    assert.ok(report.counted_peak<=report.available);++checked;
  }
  assert.ok(checked>0);
  // This Round-47 scratch refusal is now complete. The production stream
  // reserves its proven exact length, not five times an unused maximum.
  {
    const out=join(dir,'resource');const records=exportFile(projects,out);
    const record=records.records.find(r=>r.entity===7635);assert.equal(record.source_status,0);
    const metadata=JSON.parse(readFileSync(join(out,record.metadata),'utf8'));
    const entry=metadata.methods.find(m=>m.encoded_name==='func_main_0');
    const p=run(semantic,[projects,String(entry.entity),'--record-source','--language-source']);
    assert.equal(p.status,0,p.stderr);
    const text=readFileSync(join(out,record.source),'utf8');assert.equal(JSON.parse(p.stdout).source,text);
    const count=JSON.parse(run(semantic,[projects,String(entry.entity),'--record-print-budget','--language-source']).stdout);
    assert.equal(count.count_complete,true);assert.equal(count.counted_bytes,Buffer.byteLength(text));
    assert.equal(count.reservation,count.counted_bytes);
  }
  if (compiler && existsSync(compiler)) {
    const load = text => import(`data:text/javascript,${encodeURIComponent(text)}`);
    const compileAndRead = (name, text) => {
      const input = join(dir, `${name}.js`);
      const abc = join(dir, `${name}.abc`);
      const out = join(dir, name);
      writeFileSync(input, text);
      const compiled = run(compiler, ['--module', '--merge-abc', '--extension=js',
        '--target-api-version=18', '--opt-level=2', `--output=${abc}`, input]);
      assert.equal(compiled.status, 0, compiled.stderr);
      const record = exportFile(abc, out).records.find(record => record.source_status !== 2);
      assert.equal(record?.source_status, 0, JSON.stringify(record));
      assert.ok(Object.keys(record.method_positions).length > 0);
      const metadata = JSON.parse(readFileSync(join(out, record.metadata), 'utf8'));
      const entry = metadata.methods.find(method => method.encoded_name === 'func_main_0');
      assert.ok(entry);
      const measured = run(semantic, [abc, String(entry.entity), '--record-print-budget', '--language-source']);
      assert.equal(measured.status, 0, measured.stderr);
      const report = JSON.parse(measured.stdout);
      const recovered = readFileSync(join(out, record.source), 'utf8');
      assert.equal(report.count_complete, true);
      assert.equal(report.counted_bytes, Buffer.byteLength(recovered));
      assert.ok(report.counted_peak <= report.available);
      return recovered;
    };

    for (const count of [200, 201, 400]) {
      const text = Array.from({length: count}, (_, index) => `export class C${index} {
        constructor(value) { this.value = value; }
        read() {
          class Inner { static value() { return ${index}; } }
          return this.value + Inner.value();
        }
      }`).join('\n');
      const recovered = compileAndRead(`nested-${count}`, text);
      const [original, output] = await Promise.all([load(text), load(recovered)]);
      for (const index of [0, Math.floor(count / 2), count - 1]) {
        const name = `C${index}`;
        assert.equal(new output[name](7).read(), new original[name](7).read());
      }
    }

    // The member key prints on the enclosing printer and can emit another class.
    const text = `export const trace = [];
      function mark(name) { trace.push(name); return name; }
      export class Key {
        get [mark(new class { label() { return 'value'; } }().label())]() { return 9; }
      }`;
    const [original, output] = await Promise.all([load(text), load(compileAndRead('computed-key', text))]);
    assert.deepEqual(output.trace, ['value']);
    assert.equal(new output.Key().value, new original.Key().value);
    assert.deepEqual(output.trace, original.trace);
  }
  console.log(`tree_print_budget_cli_test: ${checked} exact byte counts; exact production reservation and CLI/manifest text agree`);
} finally {rmSync(dir,{recursive:true,force:true});}
