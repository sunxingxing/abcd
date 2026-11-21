export function direct(input, forward) {
  try {
    return forward([input.first, input.fallback ?? '', input.last]);
  } catch (error) {
    return error;
  }
}

export function objects(input, forward) {
  try {
    return forward([
      {value: input.first},
      {value: input.extra?.fallback ?? ''},
      {value: input.last},
    ]);
  } catch (error) {
    return error;
  }
}

export function stored(input, forward) {
  try {
    return forward({
      before: input.start,
      list: [
        {value: input.first},
        {value: input.extra ? input.fallback : ''},
        {value: input.last},
      ],
      after: input.end,
    });
  } catch (error) {
    return error;
  }
}

export function guarded(input, forward) {
  let entry = input.extra;
  const run = () => {
    try {
      return forward([
        {value: input.first},
        {value: entry.fallback ?? ''},
        {value: input.last},
      ]);
    } catch (error) {
      return error;
    }
  };
  return run();
}
