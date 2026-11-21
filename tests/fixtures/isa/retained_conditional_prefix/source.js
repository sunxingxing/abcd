export function report(input, read, provider, refresh) {
  let fallback = 0;
  try {
    const value = read(input);
    if (refresh) {
      fallback = provider.reset();
    }
    const result = provider.receiver.observe("context", "start-" + (value == null ? fallback : value.tag));
    fallback = result;
    return result;
  } catch (error) {
    return [error, fallback];
  }
}
