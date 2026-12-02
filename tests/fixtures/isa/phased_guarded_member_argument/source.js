export async function method(owner, key) {
  await owner.before();
  owner.receive(owner.context[key]?.(owner.first, owner.second));
  return owner.after('ready');
}

export function base(owner, key) {
  try {
    owner.receive(owner.context?.[key](owner.first, owner.second));
    return owner.after('ready');
  } catch (error) {
    return error;
  }
}

export async function arithmetic(owner, key) {
  await owner.before();
  const value = owner.context[key]?.(owner.first, owner.second) - 1;
  owner.receive(value);
  return owner.after('ready');
}
