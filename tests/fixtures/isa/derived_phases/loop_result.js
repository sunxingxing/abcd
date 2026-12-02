export function choose(Base) { return class extends Base {
  constructor(log, initial) {
    super(log);
    let previous = initial, current = initial;
    while (log.more()) { previous = current; current = log.next(); }
    try { log.observe(previous, current); } catch (error) { throw error; }
    return previous;
  }
}; }
