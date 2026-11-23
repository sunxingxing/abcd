export function several(out, input, codes) {
  return out.take((input.first, codes.KEY), (input.second, input.notify(), 0), input.final());
}

export async function caught(out, input, codes) {
  try {
    return out.take(codes.KEY, (await input.wait(), 0));
  } catch (error) {
    return out.caught(error);
  }
}

export function repeated(out, input, codes) {
  const results = [];
  for (let i = 0; i < 2; ++i) {
    results.push(out[input.key()](codes.KEY, (input.first, 0)));
  }
  return results;
}

export async function captured(out, input, codes) {
  const run = async () => out.consume(out.take(codes.KEY, (input.first, input.value())));
  return run();
}
