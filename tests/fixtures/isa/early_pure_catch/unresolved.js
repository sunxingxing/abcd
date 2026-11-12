export function effect(o,flag,x,y){const t=flag.q;let v=0;try{v=o.q;return o.m(v+(t?x:y))}catch(e){return [v,e]}}
