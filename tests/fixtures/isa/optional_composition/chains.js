export function call(o){return o.get?.()?.m(1);}
export function optional(o){return o.get?.()?.m?.(1);}
export function receiver(o){return o?.get?.()?.m(1);}
export function mandatory(o){return o.get?.()?.m()?.n(2);}
export function repeated(o){return o.get?.()?.m?.()?.n?.(2);}
export function members(o){return o?.a?.b?.()?.c?.()?.d;}
export function constructed(o){return o.get?.()?.m({p:new Map([["x",o.flag?1:2]])});}
export function property(o){return o.get?.()?.x;}
