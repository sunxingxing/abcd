export function direct(o,x) {return o.m((x.a?.f()).g(),x.last());}
export function computed(o,x) {return o.m((x.a?.[x.key()]()).g(x.arg()),x.last());}
export function base(o,x) {return o.m((x.a?.b).g(),x.last());}
export function nested(o,x) {return o.m((x.a?.f()).g()).h();}
export function optional(o,x) {return o.m(x.a?.f().g(),x.last());}
export function earlier(o,x) {const v=(x.a?.f()).g();return o.m(v);}
export function fallback(o,x) {return o.m((x.a || x.fallback()).g(),x.last());}
export function nullish(o,x) {return o.m((x.a ?? x.fallback()).g(),x.last());}
export function conditional(o,x) {return o.m((x.pick() ? x.a : x.fallback()).g(),x.last());}
