export function check(o, next) {
  const result = o.target.check((o.counter = next(), o.counter));
  if (result === 'a' || result === 'b') return true;
  return false;
}

export function checkComputed(o, next) {
  const result = o.target[o.key]((o.counter = next(), o.counter));
  if (result === 'a' || result === 'b') return true;
  return false;
}

export function checkBarrier(o, next, barrier) {
  const result = o.target.check((o.counter = next(), o.counter));
  barrier();
  if (result === 'a' || result === 'b') return true;
  return false;
}

export function checkLaterArgument(o, next) {
  const result = o.target.check((o.counter = next(), o.counter), o.tail);
  if (result === 'a' || result === 'b') return true;
  return false;
}
