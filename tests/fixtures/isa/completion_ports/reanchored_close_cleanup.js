export async function run(items, actions) {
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
      saved = actions.cleanup(saved);
      actions.consume(saved);
    }
  } catch (error) {
    return actions.catch(error, saved);
  }
  return actions.done(saved);
}
