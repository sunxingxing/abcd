export function fallback(o,v,c){return o.m?.(v??o.make());}
export function literal(o,v,c){o.m?.(v??'');}
export function constructed(o,v,c){return o.m?.(v??new o.C());}
export function selected(o,v,c){return o.m?.(c?o.a():o.b());}
export function multiple(o,v,c){return o.m?.(o.first(),v??o.make(),c?o.a():o.b(),o.last());}
export function nested(o,v,c){return o.m?.(o.n?.(v??o.make()));}
export function value(f,v,c){return f?.(c?v:0);}
export function logical(o,v,c){return o.m?.((c&&o.a())||(v??o.make()));}
export function capture(o,v,c){const get=()=>v;return o.m?.(c?get():o.make());}
