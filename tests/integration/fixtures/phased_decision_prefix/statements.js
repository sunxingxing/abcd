export function oneArm(o) {
  let value = o.initial();
  try {
    if (o.first() || ((o.test() && o.yes()), o.last())) return o.shared();
    return o.fallback();
  } catch (error) {
    return o.caught(error, value);
  }
}

export function twoArms(o) {
  let value = o.initial();
  try {
    if (o.first() || ((o.test() ? o.yes() : o.no()), value = o.save(), o.last())) {
      return o.shared(value);
    }
    return o.fallback(value);
  } catch (error) {
    return o.caught(error, value);
  }
}

export function chained(o) {
  try {
    if (o.first() || ((o.test() ? o.yes() : o.no()), o.middle()) ||
        ((o.second() && o.extra()), o.last())) return o.shared();
    return o.fallback();
  } catch (error) {
    return o.caught(error);
  }
}

export function mixedSelection(o) {
  let value = o.initial();
  try {
    if (o.first() || (value = (o.test() ? o.yes() : o.no()),
        (o.second() && o.extra()), o.last(value))) return o.shared(value);
    return o.fallback(value);
  } catch (error) {
    return o.caught(error, value);
  }
}

export function inLoop(o) {
  try {
    for (const value of o.items()) {
      if (o.first() || ((o.test() ? o.yes() : o.no()), o.last())) continue;
      return o.fallback(value);
    }
    return o.shared();
  } catch (error) {
    return o.caught(error);
  }
}

export function loopCarried(o) {
  let value = o.initial();
  try {
    for (const item of o.items()) {
      if (o.first(item) || ((o.test() ? o.yes() : o.no()), o.last())) {
        value = o.save(item);
      } else {
        continue;
      }
    }
    return o.shared(value);
  } catch (error) {
    return o.caught(error, value);
  }
}

export function inClosure(o) {
  return () => {
    try {
      if (o.first() || ((o.test() ? o.yes() : o.no()), o.last())) return o.shared();
      return o.fallback();
    } catch (error) {
      return o.caught(error);
    }
  };
}

export async function acrossAwait(o) {
  try {
    if (o.first() || ((o.test() && await o.yes()), o.last())) return o.shared();
    return o.fallback();
  } catch (error) {
    return o.caught(error);
  }
}

export function inFinally(o) {
  try {
    if (o.first() || ((o.test() ? o.yes() : o.no()), o.last())) return o.shared();
    return o.fallback();
  } finally {
    o.cleanup();
  }
}

export async function namedStore(o) {
  try {
    if (o.first() || (o.target.value = await o.save(), o.target.value)) return o.shared();
    return o.fallback();
  } catch (error) {
    return o.caught(error);
  }
}

export function computedStore(o) {
  try {
    if (o.first() || (o.target[o.key()] = o.save(), o.last()) ||
        (o.target.value = o.extra(), o.second())) return o.shared();
    return o.fallback();
  } catch (error) {
    return o.caught(error);
  }
}
