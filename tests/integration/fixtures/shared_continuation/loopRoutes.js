export function loopRoutes(mode, rounds, event) {
  let left = event('left', 10);
  let right = event('right', 20);
  if (mode === 0) {
    left = event('bypass', left);
  } else {
    let i = 0;
    while (i < rounds) {
      left = event('step', left + i);
      if (mode === 1) {
        const saved = left;
        left = event('swap-left', right);
        right = event('swap-right', saved);
        break;
      }
      if (mode === 2) { right = event('break-two', right); break; }
      if (mode === 3) { left = event('break-three', left); break; }
      if (mode === 4) return event('early', right);
      i++;
    }
    left = event('loop-tail', left, right);
  }
  return event('outer-tail', left, right);
}
