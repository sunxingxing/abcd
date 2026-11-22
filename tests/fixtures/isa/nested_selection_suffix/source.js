export function make(initial, host) {
  let held = initial;
  host.ready(() => held, next => { held = next; });
  return (a, b, c) => {
    try {
      return host.outer(a ?? host.first(),
        held + host.inner("tag", b ?? host.second(), c ?? host.third()));
    } catch (error) {
      return error;
    }
  };
}

export function siblings(host, a, b, c) {
  try {
    return host.outer(a ?? host.first(),
      host.inner("tag", b ?? host.second()) + host.other(c ?? host.third()));
  } catch (error) {
    return error;
  }
}
