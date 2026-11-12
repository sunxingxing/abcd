// Independent oracle: local catch precedes finally; cleanup can override completion.
export let service;
export function install(value) { service=value; }
export function direct(o,x) { let r='initial'; try { r=service.run(x ?? o.fallback); } catch(e) { o.caught(r,e); r='caught'; } finally { o.final(r); } return r; }
export function escaping(o,x) { let r='initial'; try { r=service.run(x ?? o.fallback); } finally { o.final(r); } return r; }
