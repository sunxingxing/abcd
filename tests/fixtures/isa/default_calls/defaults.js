// Default parameters whose initializer calls or constructs, possibly through
// a captured module binding or an earlier parameter.
const log = [];
const _m0 = { Writer: { create() { log.push('create'); return { label: 'writer' }; } } };
function make(x) { log.push(['make', x]); return [x]; }
export function encode(message, writer = _m0.Writer.create()) { log.push(['body', message]); return writer; }
export function derived(a, b = a.m(1, 2)) { return [b, log.slice()]; }
export function plain(a, b = make(a)) { return b; }
export function constructed(a, b = new Set()) { b.add(a); return [...b]; }
export function arithmetic(a, b = a + 1) { return b; }
export const record = log;
