export function forward(target, input) {
  try {
    return target.run(input.prefix, [...(input.items ?? [])]);
  } catch (error) {
    return error.message;
  }
}

export function returned(input) {
  try {
    return [...(input.items ?? [])];
  } catch (error) {
    return error.message;
  }
}

export async function suspended(target, input) {
  return target.run(input.prefix, [...((await input.items) ?? [])]);
}
