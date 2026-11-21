export function protectedLoop(limit, step, note) {
  let value = null;
  try {
    for (let i = 0; i < limit; ++i) {
      const status = step(i);
      if (status === 0) { value = i; break; }
      if (status === 1) { value = -i; break; }
      if (status === 2) { value = status; break; }
      if (status === 3) continue;
      value = note(i);
    }
  } catch (error) {
    value = error;
  }
  return note(value);
}

export function nestedLoops(limit, step, note) {
  let value;
  try {
    outer: for (let i = 0; i < limit; ++i) {
      for (let j = 0; j < 2; ++j) {
        const status = step(i + j);
        if (status === 1) { value = i; break outer; }
        if (status === 2) { value = j; break outer; }
        if (status === 3) continue outer;
        value = note(status);
      }
    }
  } catch (error) {
    value = note(error);
  }
  return note(value);
}
