export async function run(items, actions) {
  let saved = actions.initial;
  try {
    try {
      for (const item of items) {
        try {
          if (actions.test(item)) return await actions.value(item);
          if (actions.other(item)) break;
          await actions.step(item);
        } catch (error) {
          if (actions.handle(error)) break;
          throw error;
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
