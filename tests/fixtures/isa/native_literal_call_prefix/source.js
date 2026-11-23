export function guarded(out, input, first, second) {
  try {
    return out.take(first || '', [input.value], second || JSON.parse('{}'));
  } catch (error) {
    return input.error(error);
  }
}

export function nested(out, input, first, second) {
  try {
    return out.take([{left: input.value}, [input.detail]], first || input.left(), second || input.right());
  } catch (error) {
    return input.error(error);
  }
}

export function several(out, input, first, second) {
  try {
    return out.take(first || input.left(), {outer: {value: input.value}}, [input.detail],
      second || input.right(), input.tail());
  } catch (error) {
    return input.error(error);
  }
}

export function expanded(out, input, first, second) {
  try {
    return out.take(first || input.left(), [input.value, ...input.values()], second || input.right());
  } catch (error) {
    return input.error(error);
  }
}

export function copied(out, input, first, second) {
  try {
    return out.take(first || input.left(), {...input.value, detail: input.detail}, second || input.right());
  } catch (error) {
    return input.error(error);
  }
}

export function computed(out, input, first, second) {
  try {
    return out[input.key()](first || input.left(), [input.value], second || input.right());
  } catch (error) {
    return input.error(error);
  }
}

export function repeated(out, input, first, second) {
  for (let index = 0; index < input.count; ++index) {
    try {
      out.take(first || input.left(), [input.value], second || input.right());
    } catch (error) {
      input.error(error);
    }
  }
}

export async function suspended(out, input, first, second) {
  try {
    return out.take(first || '', [await input.wait()], second || input.right());
  } catch (error) {
    return input.error(error);
  }
}

export function captured(input) {
  const fn = (item) => out.take(first || '', [item.value], second || JSON.parse('{}'));
  input.observe(fn);
  const {out, first, second} = input;
  return fn;
}
