export function forwarded(xs, ys, visit) {
  for (const x of xs) {
    try {
      for (const y of ys(x)) {
        if (visit(x, y)) return y;
      }
      visit(x);
    } catch (error) {
      throw error;
    }
  }
}

export function forwardedBranch(xs, ys, visit, flag) {
  outer: for (const x of xs) {
    try {
      for (const y of ys(x)) {
        if (visit(x, y)) break outer;
      }
      visit(x, flag);
    } catch (error) {
      if (flag) throw error;
      throw error;
    }
  }
}

export function forwardedTwice(xs, ys, visit) {
  for (const x of xs) {
    try {
      try {
        for (const y of ys(x)) {
          if (visit(x, y)) return y;
        }
        visit(x);
      } catch (error) {
        throw error;
      }
    } catch (error) {
      throw error;
    }
  }
}
