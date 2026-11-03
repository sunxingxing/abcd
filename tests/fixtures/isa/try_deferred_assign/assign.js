// Assignments in a try body whose final register move es2abc places after
// the protected range (a pure copy reached only from the normal exit).
export function parse(s) { let r = null; try { r = JSON.parse(s); } catch (e) {} return r; }
export function call(s, g) { let r = null; try { r = g(s); } catch (e) { g(e); } return r; }
export function chain(s, g) { let r = 0; try { r = g(s); r = r + 1; } catch (e) {} return r; }
export function both(s, g) { let r = 'init'; try { r = g(s); } catch (e) { r = 'caught'; } return r; }
