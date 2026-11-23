export function whileBreak(xs, o) {
  exit: while (o.again()) {
    for (const x of xs) {
      if (o.quit(x)) break exit;
      o.step(x);
    }
    o.exhausted();
  }
  if (o.test()) o.yes(); else o.no();
  return o.end();
}

export function doWhileBreak(xs, o) {
  exit: do {
    for (const x of xs) {
      if (o.quit(x)) break exit;
      o.step(x);
    }
    o.exhausted();
  } while (o.again());
  if (o.test()) o.yes(); else o.no();
  return o.end();
}

export function switchBreak(xs, o) {
  let result = 0;
  exit: do {
    for (const x of xs) {
      switch (o.kind(x)) {
        case 1: result = o.save(x); break exit;
        case 2: result = o.keep(x); break;
        default: continue;
      }
      result += o.step(x);
    }
    result += o.exhausted();
  } while (o.again());
  if (o.test()) result += o.yes(); else result += o.no();
  return [result, o.end()];
}

export function nestedBreak(xs, o) {
  exit: while (o.again()) {
    for (const x of xs) {
      for (const y of o.child(x)) {
        if (o.quit(y)) break exit;
        o.step(y);
      }
    }
    o.exhausted();
  }
  if (o.test()) o.yes(); else o.no();
  return o.end();
}

export function distantBreak(xs, o) {
  exit: while (o.again()) {
    while (o.more()) {
      for (const x of xs) {
        if (o.quit(x)) break exit;
        o.step(x);
      }
      o.exhausted();
    }
    o.mid();
  }
  if (o.test()) o.yes(); else o.no();
  return o.end();
}
