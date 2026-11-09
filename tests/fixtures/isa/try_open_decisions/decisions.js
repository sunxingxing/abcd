export function emptyCatch(g, a, b, n) {
  for (let i = 0; i < n; i++) {
    try {
      if (!a || !b) {
        g(i);
      }
    } catch (e) {
    }
  }
}

export function withElse(g, a, b, n) {
  for (let i = 0; i < n; i++) {
    try {
      if (!a || !b) {
        g(i);
      } else {
        g(-i);
      }
    } catch (e) {
      g('caught');
    }
  }
}

export function threeTests(g, a, b, n) {
  for (let i = 0; i < n; i++) {
    try {
      if (!a || !b || i === 1) {
        g(i);
      }
    } catch (e) {
    }
    g('after');
  }
}
