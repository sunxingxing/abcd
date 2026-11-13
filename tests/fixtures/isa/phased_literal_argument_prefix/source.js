export async function attempt(target, arg, source) {
  let captured = arg;
  const keep = () => captured;
  await target.method(captured, {value: source.value ?? undefined, keep});
  return keep;
}
