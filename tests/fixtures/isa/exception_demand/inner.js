export function make(v){return class C {run(items){let x=v;for(const f of items){const read=()=>x;const unused=x;f(read);}}};}
