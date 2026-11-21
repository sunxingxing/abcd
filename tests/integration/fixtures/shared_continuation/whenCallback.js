export function whenCallback(probe, mode, later) {
  const state = later;
  const left = () => probe.left(state);
  const middle = () => probe.middle(state);
  const right = () => probe.right(state);
  let selected;
  if (mode === 0) selected = left;
  else if (mode === 1) selected = middle;
  else selected = right;
  probe.when(mode, selected);
  return probe.tail(state);
}
