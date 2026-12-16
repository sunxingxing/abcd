export function scan(test, visit) {
  outer: while (test(0)) {
    while (test(1)) {
      if (test(2)) continue;
      if (test(3)) break outer;
      while (test(4)) {
        visit(4);
        if (test(5)) break outer;
      }
      for (let j = 0; test(10); ++j) visit(j);
      if (test(6)) {
        while (test(7)) visit(7);
      } else {
        while (test(8)) visit(8);
      }
      while (test(9)) visit(9);
      if (test(14)) return visit(14);
      continue outer;
    }
    visit(11);
  }
  visit(12);
}

export function withoutFor(test, visit) {
  outer: while (test(0)) {
    while (test(1)) {
      if (test(2)) continue;
      if (test(3)) break outer;
      while (test(4)) {
        visit(4);
        if (test(5)) break outer;
      }
      if (test(6)) {
        while (test(7)) visit(7);
      } else {
        while (test(8)) visit(8);
      }
      while (test(9)) visit(9);
      continue outer;
    }
    visit(11);
  }
  visit(12);
}

export function guardedChild(test, visit) {
  try {
    while (test(0)) {
      if (!test(2)) continue;
      if (test(6)) {
        while (test(4)) {
          if (test(5)) return visit(4);
        }
      }
      return visit(8);
    }
  } catch (error) {
    visit(15);
    throw error;
  }
  return visit(12);
}

export function guardedCount(test, visit) {
  try {
    for (let i = 0; test(0); ++i) {
      if (!test(2)) continue;
      if (test(6)) {
        for (let j = 0; test(4); ++j) {
          if (test(5)) throw visit(4);
        }
      }
      return visit(8);
    }
  } catch (error) {
    visit(15);
    throw error;
  }
  return visit(12);
}

export function protectedScan(test, visit) {
  try {
    outer: for (let i = 0; test(0); ++i) {
      if (!test(2)) continue;
      for (let j = 0; test(4); ++j) {
        visit(4);
        if (test(5)) break outer;
      }
      visit(8);
      break;
    }
    return visit(12);
  } catch (error) {
    visit(15);
    throw error;
  }
}

export async function protectedAwait(test, visit) {
  try {
    await visit(16);
    while (test(0)) {
      if (test(2)) {
        while (test(4)) visit(4);
        if (test(6)) return visit(8);
        break;
      }
    }
    return visit(12);
  } catch (error) {
    visit(15);
    throw error;
  }
}

// A bypass and the first child share a join before another optional child.
export function optionalChildren(test, visit) {
  try {
    while (test(0)) {
      if (test(2)) continue;
      if (test(1)) while (test(6)) visit(4);
      if (test(7)) while (test(8)) visit(8);
      break;
    }
    return visit(12);
  } catch {
    return visit(14);
  }
}

export async function splitJoin(test, visit) {
  try {
    for (let i = 0; test(0); ++i) {
      if (test(2)) continue;
      if (test(1)) for (let j = 0; test(6); ++j) visit(4);
      visit(i);
      if (test(7)) for (let k = 0; test(8); ++k) visit(8);
      break;
    }
    return visit(12);
  } catch {
    return visit(14);
  }
}
