export function swallow(items, visit) {
  for (const value of items) {
    try { visit(value); } catch (error) {}
  }
  return 17;
}

export function branchCatch(items, visit, stop) {
  for (const value of items) {
    try { visit(value); } catch (error) {
      if (stop) continue;
    }
  }
  return 17;
}

export function captured(items, visit) {
  return () => {
    for (const value of items) {
      try { visit(value); } catch (error) {}
    }
    return 17;
  };
}

export function mixed(items, visit) {
  for (const value of items) {
    try { visit(value); } catch (error) {}
  }
  for (const value of items) visit(value);
  return 17;
}

export function rethrow(items, visit) {
  for (const value of items) {
    try { visit(value); } catch (error) { throw error; }
  }
  return 17;
}

export function mixedSnapshots(input, visit) {
  let fixed = 0;
  let carried = 0;
  try {
    fixed = input.fixed();
    for (const value of input.items) {
      carried = visit(carried, value);
    }
  } catch (error) {
    return [fixed, carried, error];
  }
  return [fixed, carried];
}

export function closeSnapshot(items, visit, stop) {
  let carried = 0;
  try {
    for (const value of items) {
      carried = value;
      visit(value);
      if (stop && carried > 1) break;
    }
  } catch (error) {
    const observed = carried;
    if (observed) return [19, observed, error];
    return [7, observed, error];
  }
  return [19, carried];
}

export function closeActivations(items, visit, stop) {
  let prior = -1;
  for (let lap = 0; lap < 2; ++lap) {
    let carried = 0;
    try {
      for (const value of items) {
        carried = value;
        visit(value);
        if (stop && carried > 1) break;
      }
    } catch (error) {
      return [prior, carried, error];
    }
    prior = carried;
  }
  return [prior];
}
