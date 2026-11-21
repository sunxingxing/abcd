export function nest(receiver, provider, input) {
  try {
    return receiver.observe(provider.lookup(input?.id) ?? "");
  } catch (error) {
    return error;
  }
}

export function ordered(receiver, first, second, input) {
  try {
    return receiver.observe(
      first.lookup(input?.first) ?? "",
      second.lookup(input?.second) ?? "",
    );
  } catch (error) {
    return error;
  }
}

export function deep(receiver, first, second, input) {
  try {
    return receiver.observe(
      first.lookup(second.lookup(input?.second) ?? "") ?? "",
    );
  } catch (error) {
    return error;
  }
}
