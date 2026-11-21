export function orArgs(receiver, input, tag, fallback) {
  try {
    return receiver.observe(tag, input?.ok || false, input?.value || fallback);
  } catch (error) {
    return error;
  }
}

export function andArgs(receiver, input, tag, fallback) {
  try {
    return receiver.observe(tag, input?.ok && false, input?.value && fallback);
  } catch (error) {
    return error;
  }
}

export function nullishArgs(receiver, input, tag, fallback) {
  try {
    return receiver.observe(tag, input?.ok ?? false, input?.value ?? fallback);
  } catch (error) {
    return error;
  }
}

export function retainedFallback(receiver, input, tag, compute) {
  try {
    const fallback = compute();
    return receiver.observe(tag, input?.ok || false, input?.value || fallback);
  } catch (error) {
    return error;
  }
}
