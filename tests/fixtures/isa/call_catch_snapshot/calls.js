export async function or(o) {
  let value = 0;
  try {
    value = await o.start();
    const result = o.target.m(o.arg || "");
    o.after(result);
    return result;
  } catch (e) {
    return [value, e];
  }
}

export async function and(o) {
  let value = 0;
  try {
    value = await o.start();
    const result = o.target.m(o.arg && o.fallback);
    o.after(result);
    return result;
  } catch (e) {
    return [value, e];
  }
}

export async function earlier(o) {
  let value = 0;
  try {
    value = await o.start();
    const result = o.target.m(o.before(), o.arg || "");
    o.after(result);
    return result;
  } catch (e) {
    return [value, e];
  }
}

export async function ancestor(o) {
  let value = 0;
  try {
    value = await o.start();
    const result = o.outer.m(o.target.m(o.arg || ""));
    o.after(result);
    return result;
  } catch (e) {
    return [value, e];
  }
}

export async function composed(o) {
  let value = 0;
  try {
    value = await o.start();
    const result = o.target.m((o.arg + 1) || o.fallback);
    o.after(result);
    return result;
  } catch (e) {
    return [value, e];
  }
}
