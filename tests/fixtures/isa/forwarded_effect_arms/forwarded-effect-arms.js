export function compare(o, modes, t, x, y) {
  return o.min(t == modes.low ? x : (t == modes.high, y));
}

export function strict(o, modes, t, x, y) {
  return o.min(t === modes.low ? x : (t === modes.high, y));
}

export function caught(o, modes, t, x, y) {
  try {
    return o.min(t == modes.low ? x : (t == modes.high, y));
  } catch (error) {
    return error;
  }
}

export async function resumed(o, modes, t, x, y) {
  await modes.resume;
  return o.min(t == modes.low ? x : (modes.side(t), y));
}

export function earlier(o, modes, t, x, y) {
  let selected;
  try {
    selected = t == modes.low ? x : (t == modes.high, y);
  } catch (error) {
    return error;
  }
  return o.min(selected);
}
