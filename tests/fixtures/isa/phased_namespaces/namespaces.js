// Namespace imports in a module entry that also has a top-level try/catch.
import * as P from 'node:path';
export const sep = P.sep;
export function join(a, b) { return P.join(a, b); }
export function ns() { return [typeof P, Object.keys(P).includes('basename')]; }
export const state = [];
try { state.push(P.basename('/a/b')); } catch (e) { state.push('caught'); }
