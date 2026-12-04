export async function reacquire(batches, actions, override) {
  let saved = actions.initial;
  for (let n = 0; n < batches.length; ++n) {
    try {
      try {
        for (const item of batches[n]) {
          for (let i = 0; i < 2; ++i) {
            if (actions.test(item)) return await actions.value(item);
            if (actions.other(item)) break;
            await actions.step(item);
          }
          if (actions.advance(item)) break;
        }
        saved = actions.exhausted(saved);
      } finally {
        if (override[n]) return 42;
      }
    } catch (error) {
      return actions.catch(error, saved);
    }
  }
  return actions.done(saved);
}
