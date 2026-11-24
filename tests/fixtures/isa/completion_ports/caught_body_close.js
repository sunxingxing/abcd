export function bodyCatch(outer, inner, observe) {
  for (const a of outer) {
    for (const b of inner(a)) {
      try {
        if (observe('return', a, b)) return b;
      } catch (error) {
        observe('catch', error);
      }
    }
  }
}
