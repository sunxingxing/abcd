export function read(provider, log) {
  const result = [];
  let rows;
  try {
    rows = provider.rows();
  } catch (error) {
    log(error);
    return result;
  }
  for (const row of rows) {
    result.push(row);
  }
  return result;
}
