export async function run(o) {
  let value = 0;
  try {
    value = await o.start();
    const result = o.target.m(o.arg || '');
    o.after(result);
    return result;
  } catch (e) {
    return [value, e];
  }
}
