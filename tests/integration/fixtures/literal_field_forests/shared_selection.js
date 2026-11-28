export async function run(receiver, input, effects) {
  try {
    return await receiver.method({
      first: effects.before(),
      attrs: {
        head: effects.head,
        chosen: !input?.items || !(input?.items.length > 0)
          ? ""
          : input?.items[0].name,
        last: effects.last,
      },
      tail: await effects.after(),
    });
  } catch (error) {
    return error.name;
  }
}

export async function trailing(receiver, input, effects) {
  try {
    return await receiver.method({
      first: effects.before(),
      attrs: {
        head: effects.head,
        chosen: !input?.items || !(input?.items.length > 0)
          ? ""
          : input?.items[0].name,
        last: effects.last,
      },
      tail: effects.afterSync(),
    }, effects.final());
  } catch (error) {
    return error.name;
  }
}
