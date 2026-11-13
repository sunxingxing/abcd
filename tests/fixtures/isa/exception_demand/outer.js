export function make(v){return class C {run(items){let x=v;const read=()=>x;for(const f of items){const unused=x;f(read);}}};}
