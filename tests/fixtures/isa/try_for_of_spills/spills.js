export const helper = { wrap: value => [value], pick: value => value };

export function build(visit, items) {
  const out = {};
  try {
    for (const key of items) {
      out[key] = visit(key);
    }
  } catch (error) {
    out.error = visit(error);
  }
  return out;
}

export function guarded(visit, items) {
  const out = {};
  try {
    const wrapped = helper.wrap(items);
    const picked = helper.pick(wrapped[0]);
    for (const key of picked) {
      out[key] = visit(key);
    }
  } catch (error) {
    out.error = helper.pick(error);
  }
  return out;
}

export function trailing(visit, items) {
  const out = {};
  const base = visit('base');
  try {
    out.base = base;
    for (const key of items) {
      visit(key);
    }
    out.done = true;
  } catch (error) {
    out.base2 = base;
    out.error = error;
  }
  return out;
}

export function cleanup(visit, items) {
  const out = {};
  try {
    for (const key of items) {
      out[key] = visit(key);
    }
  } finally {
    visit(out);
  }
  return out;
}

export function mixed(visit, items) {
  let value = 1;
  if (items) {
    value = visit('first');
  }
  try {
    visit(value);
    try {
      visit('inner');
    } catch (error) {
      visit(error);
    }
    visit('after');
  } catch (error) {
    visit(error);
  }
  return visit(visit === items, value);
}

export function stops(visit, items) {
  try {
    for (const key of items) {
      visit(key);
      if (key === 'a') {
        break;
      }
    }
  } catch (error) {
    return error;
  }
  return 1;
}

export function returns(visit, items) {
  try {
    for (const key of items) {
      if (key === 'b') {
        return key;
      }
      visit(key);
    }
  } catch (error) {
    return error;
  }
  return 1;
}

export function kept(visit, items) {
  const out = {};
  try {
    for (const key of items) {
      if (key === 'b') {
        break;
      }
      out[key] = visit(key);
    }
  } catch (error) {
    visit(error);
  }
  return out;
}
