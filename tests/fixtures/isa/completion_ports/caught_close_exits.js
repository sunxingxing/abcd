export function catchReturn(outer, inner, observe) {
  outerLoop: for (const a of outer) {
    for (const b of inner(a)) {
      try {
        if (observe('return', a, b)) return b;
      } catch (error) {
        observe('catch', error); return error;
      }
    }
  }
}

export function catchBreakOuter(outer, inner, observe) {
  outerLoop: for (const a of outer) {
    for (const b of inner(a)) {
      try {
        if (observe('return', a, b)) return b;
      } catch (error) {
        observe('catch', error); break outerLoop;
      }
    }
  }
}
