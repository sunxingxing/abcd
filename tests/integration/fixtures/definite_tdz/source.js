export function propagate(visit) {
  visit('before');
  return pending;
  let pending;
}

export function branch(visit, choice) {
  switch (choice) {
    case 1: {
      visit('before');
      return pending;
      let pending;
    }
    case 2: return visit('two');
    default: return visit('normal');
  }
}

export function loop(visit, count) {
  for (let i = 0; i < count; ++i) {
    visit(i);
    if (i) {
      visit(pending);
      let pending;
    }
  }
  return visit('normal');
}

export function closure(visit) {
  let saved = visit('capture');
  return () => {
    visit(saved);
    return pending;
    let pending;
  };
}

export function cleanup(visit, choice) {
  try {
    try {
      if (choice) {
        visit('before');
        visit(pending);
        let pending;
      }
      visit('normal');
    } catch (error) { visit(error); }
  } finally { visit('finally'); }
  return visit('after');
}

export function conditional(visit, choice) {
  const read = () => {
    try {
      if (choice === 1) { return pending; let pending; }
      return ready;
    } catch (error) { visit(error); return error; }
  };
  if (choice === 2) visit(read());
  let ready = 3;
  return read;
}
