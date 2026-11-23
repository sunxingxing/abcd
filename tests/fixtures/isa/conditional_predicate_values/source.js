export async function choose(out, input, flags) {
  return out.take(input.first?.detail?.status === 0 ? flags.SELF
    : input.second?.detail?.status == 1 ? flags.ALL : "");
}

export async function caught(out, input, flags) {
  try {
    return out.take(input.first?.detail?.status === 0 ? flags.SELF
      : await input.second?.detail?.status == 1 ? flags.ALL : "");
  } catch (error) {
    return out.caught(error);
  }
}

export async function repeated(out, input, flags) {
  const results = [];
  for (let round = 0; round < 2; ++round) {
    results.push(out.take(input.first?.detail?.status === 0 ? flags.SELF
      : input.second?.detail?.status == 1 ? flags.ALL
      : input.third?.detail?.status ? flags.LAST : ""));
  }
  return results;
}

export async function captured(out, input, flags) {
  const run = async () => out.take(input.first?.read()?.status === 0 ? flags.SELF
    : input.second?.read()?.status == 1 ? flags.ALL : "");
  return run();
}
