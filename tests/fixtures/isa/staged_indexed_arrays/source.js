export function observe(input, first) {
  const items = [{value: first?.value}];
  input.use(items);
  return items;
}

export function consumeOnce(input, first) {
  const items = [{value: first?.value}, input.step()];
  input.use(items);
}

export function mutate(input, first, second, third) {
  const items = [[{value: first?.value}], {value: second?.value}, input.step(), {value: third?.value}];
  const alias = items;
  input.use(alias);
  if (input.append) alias.push(input.step());
  if (input.replace) items[0] = {value: third?.value};
  input.other(items);
  return items;
}

export function values(input, first, second, third) {
  const items = [first?.value, second?.value, third?.value];
  input.use(items);
  return items;
}

export function repeat(input, first, second, third) {
  for (let index = 0; index < input.count; ++index) {
    const items = [{value: first?.value}, {value: second?.value}, {value: third?.value}];
    input.use(items);
    if (input.append) items.push(index);
    input.other(items);
  }
}

export function capture(input, first) {
  const items = [{value: input.pick()?.(() => first.value)}, input.step()];
  input.use(items);
  return () => items;
}

export function caught(input, first, second) {
  try {
    const items = [{value: first?.value}, {value: second?.value}];
    input.use(items);
    return items;
  } catch (error) {
    return input.error(error);
  }
}

export async function resumed(input, first) {
  const items = [{value: first?.value}, {value: await input.wait()}];
  input.use(items);
  return items;
}
