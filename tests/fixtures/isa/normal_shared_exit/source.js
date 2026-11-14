export function attempt(o, a, b) {
  try {
    if (a || b) { o.shared(); }
    else { if (o.choose()) return o.first(); else return o.second(); }
  } catch (error) { o.caught(error); }
  return o.after();
}
export function loop(o, a, b) {
  try {
    if (a || b) { o.shared(); }
    else { while (o.more()) o.tick(); return o.second(); }
  } catch (error) { o.caught(error); }
  return o.after();
}
