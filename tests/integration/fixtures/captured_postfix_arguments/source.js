export function increment(owner, initial) {
  let counter = initial;
  return value => owner.accept(owner.argument(value), counter++ > 0);
}

export function decrement(owner, initial) {
  let counter = initial;
  return value => owner.accept(owner.argument(value), counter-- < 0);
}
