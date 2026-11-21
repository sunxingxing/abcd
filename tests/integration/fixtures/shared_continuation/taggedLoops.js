export function taggedLoops(outerCount, innerCount, choose, event) {
  let value = 0;
  outer: for (let i = 0; i < outerCount; i++) {
    for (let j = 0; j < innerCount; j++) {
      const mode = choose(i, j);
      if (mode === 0) continue outer;
      if (mode === 1) break outer;
      if (mode === 2) break;
      if (mode === 3) return event('return', i, j, value);
      value = event('inner-tail', i, j, value);
    }
    value = event('iteration-tail', i, value);
  }
  return event('outer-tail', value);
}
