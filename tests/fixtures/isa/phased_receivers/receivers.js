// A parameter reassigned inside a try, then used as a method-call receiver
// (phased graphs read it through a pure register copy).
export function reparse(s) { if (typeof s === 'string') { try { s = JSON.parse(s); } catch (e) {} } return s.map(x => x * 2); }
export function guarded(s, g) { try { s = g(s); } catch (e) { s = [e.message]; } return s.join('|'); }
