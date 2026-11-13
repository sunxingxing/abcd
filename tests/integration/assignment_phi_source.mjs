import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';

// Independent instruction-order oracle: capture the reference before evaluating
// its argument; the store yields its RHS even when the setter changes the callee.
function oracle(target, invoke, rhs) {
  const callee = target.member;
  let value = target.field;
  if (value === null || value === undefined) {
    value = invoke ? rhs() : rhs;
    target.field = value;
  }
  return Reflect.apply(callee, target, [value]);
}
const object = Object.freeze({identity: 'rhs'});
const values = [undefined, null, false, 0, '', 'value', object];
function run(fn, invoke, initial, result, fail, mutate) {
  const events = [];
  const event = (name, ...args) => {
    events.push([name, ...args]);
    if (fail === name) throw name;
  };
  let changed = false;
  const target = {
    get member() {
      event('callee', changed);
      const captured = changed;
      return function(value) {
        event('call', this === target, captured, value);
        return value;
      };
    },
    get field() { event('get'); return initial; },
    set field(value) { event('set', value); if (mutate) changed = true; },
  };
  const rhs = invoke ? function() { event('rhs'); return result; } : result;
  try { return {events, value: fn(target, invoke, rhs)}; }
  catch (error) { return {events, error}; }
}
const rows = execFileSync(process.argv[2], ['--phi-sources'], {encoding:'utf8'}).trim().split('\n');
assert.equal(rows.length, 16);
let cases = 0;
for (const row of rows) {
  const [invokeText, copies, split, hex] = row.split(' ');
  const invoke = invokeText === '1';
  const source = Buffer.from(hex, 'hex').toString();
  const recovered = Function(`return ${source}`)();
  for (const initial of values) for (const result of values)
    for (const fail of ['', 'callee', 'get', 'rhs', 'set', 'call'])
      for (const mutate of [false, true]) {
        assert.deepEqual(run(recovered, invoke, initial, result, fail, mutate),
          run(oracle, invoke, initial, result, fail, mutate), `${invokeText}/${copies}/${split}: ${source}`);
        ++cases;
      }
}
const mutants = [
  (t,i,r) => { const f=t.member; const v=t.field??(i?r():r); return f.call(t,v); },
  (t,i,r) => { const v=t.field??(t.field=i?r():r); return t.member(v); },
  (t,i,r) => { const f=t.member; const v=t.field??(t.field=i?r():r); return f(v); },
  (t,i,r) => { const f=t.member; const v=t.field??(t.field=i?r():r); return f.call(t,t.field); },
];
for (const mutant of mutants) assert.notDeepEqual(
  run(mutant,true,null,object,'',true),run(oracle,true,null,object,'',true));
console.log(`${rows.length} sources; ${cases} differential cases; ${mutants.length} rejected mutants`);
