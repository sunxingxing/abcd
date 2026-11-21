export async function mixed(n, keep, wait) {
  const read = () => late;
  keep(read);
  let late = n;
  for (let i = 0; i < n; i++) {
    const value = new Object(i);
    keep(() => value);
  }
  return await wait;
}
