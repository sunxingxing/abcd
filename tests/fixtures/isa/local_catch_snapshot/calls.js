export async function optional(o, flag) {
  let value = 0;
  try {
    value = await o.start();
    const result = flag?.field;
    o.target.m(o.arg || "");
    o.after(value, result);
    return result;
  } catch (e) {
    return [value, e];
  }
}

export async function member(o, flag) {
  let value = 0;
  try {
    value = await o.start();
    const result = o.target?.field;
    o.target.m(o.arg || "");
    o.after(value, result);
    return result;
  } catch (e) {
    return [value, e];
  }
}

export async function conditional(o, flag) {
  let value = 0;
  try {
    value = await o.start();
    const result = flag ? o.left : o.right;
    o.target.m(o.arg || "");
    o.after(value, result);
    return result;
  } catch (e) {
    return [value, e];
  }
}

export async function logical(o, flag) {
  let value = 0;
  try {
    value = await o.start();
    const result = flag || o.right;
    o.target.m(o.arg || "");
    o.after(value, result);
    return result;
  } catch (e) {
    return [value, e];
  }
}
