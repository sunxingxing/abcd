export function increment(target, initial) {
  let value = initial;
  return [
    () => target.send("count:" + ++value + ";"),
    () => value,
    next => { value = next; }
  ];
}
export function decrement(target, initial) {
  let value = initial;
  return [
    () => target.send("count:" + --value + ";"),
    () => value,
    next => { value = next; }
  ];
}
