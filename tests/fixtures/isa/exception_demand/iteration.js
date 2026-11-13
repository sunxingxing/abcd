export function make(v){return class C {run(items){for(const f of items){let x=f;const read=()=>x;const unused=x;v(read);}}};}
