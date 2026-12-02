export function scalar(obj) {
  const original = obj.box?.value;
  const saved = original ?? obj.fallback;
  switch (obj.kind) {
    case 0: obj.case0(saved);
    case 1: obj.case1(saved); break;
    case 2: obj.case2(saved); break;
    default: obj.otherCase(saved);
  }
  return obj.finish([original, saved]);
}

export function explicit(obj) {
  let saved = obj.box;
  switch (saved) {
    case null:
    case undefined: saved = obj.fallback; break;
  }
  switch (obj.kind) {
    case 0:
    case 1: obj.case1(saved);
    case 2: obj.case2(saved); break;
    default: obj.otherCase(saved);
  }
  return obj.finish(saved);
}

export function multiple(obj) {
  const first = obj.box?.value ?? obj.fallback;
  const second = obj.second?.value ?? obj.alternate;
  switch (obj.kind) {
    case 0: obj.case0(first);
    case 1: obj.case1(second); break;
    case 2: obj.case2(first); break;
    default: obj.otherCase(second);
  }
  return obj.finish([first, second]);
}

export function sharedFollow(obj) {
  let saved = obj.box;
  switch (obj.kind) {
    case 0: obj.case0(saved);
    case 1: obj.case1(saved); break;
    case 2: obj.case2(saved); break;
    default: obj.otherCase(saved);
  }
  if (obj.enter) {
    switch (saved) {
      case null:
      case undefined: saved = obj.fallback; break;
    }
  }
  return obj.finish(saved);
}
