export function captured(source) {
  const [first, second] = source;
  return () => [first, second];
}

export async function stepped(promise, source) {
  try {
    await promise;
    const [first, second] = source();
    return () => [first, second];
  } catch (error) {
    return () => error;
  }
}

export function capturedLoop(source) {
  const output = [];
  for (const row of source) {
    const [first, second] = row.split(',');
    output.push(() => [first, second]);
  }
  return output;
}
