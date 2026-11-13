export function guarded(o,v,c){try{return o.m?.(v??o.make());}catch(e){return e;}}
