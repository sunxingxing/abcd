// `||` / `&&` chains as member-call arguments in functions compiled through
// the exception-phased route: the inner selection is the outer one's test.
export function orOrOr(o, a) { try { return o.m(a.b || a.c || a.d); } catch (e) { return e.name; } }
export function andAndAnd(o, a) { try { return o.m(a.b && a.c && a.d); } catch (e) { return e.name; } }
export function fourLong(o, a) { try { return o.m(a.b || a.c || a.d || a.e); } catch (e) { return e.name; } }
export function andThenOr(o, a) { try { return o.m(a.b && a.c || a.d); } catch (e) { return e.name; } }
export function orThenAnd(o, a) { try { return o.m((a.b || a.c) && a.d); } catch (e) { return e.name; } }
export function optionalTest(o, a, c) { try { return o.m(a?.b ? c : 1); } catch (e) { return e.name; } }
export function secondArgument(o, a) { try { return o.m(1, a.b || a.c || a.d); } catch (e) { return e.name; } }
export function laterArgument(o, a) { try { return o.m(a.b || a.c || a.d, a.e); } catch (e) { return e.name; } }
export function chainThenCall(o, a) { try { return o.m(a.b || a.c || a.d).n(a.e); } catch (e) { return e.name; } }
export function callTest(o, a) { try { return o.m(a.f() || a.g() || a.d); } catch (e) { return e.name; } }
export async function asyncChain(o, a) { await 0; return o.m(a.b || a.c || a.d); }
export async function asyncOptional(o, a, c) { await 0; return o.m(a?.b ? c : 1); }
export async function asyncThrowing(o, a) { await 0; return o.m(a.b && a.c && a.d); }
