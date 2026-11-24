export async function consume(items, use) {
  for await (const value of items) use(value);
}

export async function early(items, use, stop) {
  for await (const value of items) {
    await use(value);
    if (value === stop) return value;
  }
}

export async function caught(items, use, recover) {
  try {
    for await (const value of items) {
      if (use(value)) break;
    }
  } catch (error) {
    recover(error);
  }
}

export async function mixed(outer, inner, use) {
  for (const item of outer) {
    for await (const value of inner) {
      if (await use(item, value)) break;
    }
  }
}
