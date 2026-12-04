export async function overrideFromFor(items, actions, override) {
  let saved = actions.initial;
  try {
    try {
      for (const item of items) {
        for (let i = 0; i < 2; ++i) {
          if (actions.test(item)) return await actions.value(item);
          if (actions.other(item)) break;
          await actions.step(item);
        }
      }
      saved = actions.exhausted(saved);
    } finally {
      if (override) return 42;
    }
  } catch (error) {
    return actions.catch(error, saved);
  }
  return actions.done(saved);
}

export async function overrideFromWhile(items, actions, override) {
  let saved = actions.initial;
  try {
    try {
      for (const item of items) {
        while (actions.again(item)) {
          if (actions.test(item)) return await actions.value(item);
          if (actions.other(item)) break;
          await actions.step(item);
        }
      }
      saved = actions.exhausted(saved);
    } finally {
      if (override) return 42;
    }
  } catch (error) {
    return actions.catch(error, saved);
  }
  return actions.done(saved);
}
