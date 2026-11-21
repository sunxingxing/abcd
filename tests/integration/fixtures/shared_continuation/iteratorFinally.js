export function iteratorFinally(xs, mode, event) {
  try {
    loop: for (const item of xs) {
      switch (mode) {
        case 0: event('zero', item); break loop;
        case 1: event('one', item);
        case 2: return event('two', item);
        default: throw event('body-throw', item);
      }
    }
    return event('inside-tail', mode);
  } finally {
    event('cleanup', mode);
  }
}
