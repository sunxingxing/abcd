export function iterationCapture(probe, count) {
  let total = 0;
  const callbacks = [];
  for (let i = 0; i < count; i++) {
    if (probe.choose(i)) {
      callbacks.push(() => probe.read('arrow', i, total, this));
    } else {
      callbacks.push(function () { return probe.read('function', i, total, this); });
    }
    total = probe.tail(i, total);
  }
  return callbacks;
}
