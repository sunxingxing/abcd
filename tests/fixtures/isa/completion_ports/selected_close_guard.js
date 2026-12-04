export function run(items, a) {
  const read = () => captured;
  let captured = a.initial;
  let saved = a.initial;
  try {
    for (const item of items) {
      if (a.test(item)) saved = a.value(item);
      for (const e of a.next(item)) return e ? captured : 7;
    }
  } catch (error) {
    return a.catch(error, saved);
  }
  return a.done(read());
}
