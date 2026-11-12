export function direct(o, flag, input) {
  try { return o.m(flag ? {x: input.x} : {y: input.y}); }
  catch (e) { return input.caught(e); }
}

export async function directAsync(o, flag, input) {
  return o.m(flag ? {x: input.x} : {y: input.y});
}

export function following(o, flag, input) {
  try { return o.m(flag ? undefined : {x: () => input.x}, {v: 1}); }
  catch (e) { return input.caught(e); }
}

export async function followingAsync(o, flag, input) {
  return o.m(flag ? undefined : {x: () => input.x}, {v: 1});
}

export function plain(o, flag, input) {
  try { return o(flag ? {x: input.x} : {y: input.y}); }
  catch (e) { return input.caught(e); }
}

export async function plainAsync(o, flag, input) {
  return o(flag ? {x: input.x} : {y: input.y});
}

export function returned(o, flag, input) {
  try { return flag ? {x: input.x} : {y: input.y}; }
  catch (e) { return input.caught(e); }
}

export async function returnedAsync(o, flag, input) {
  return flag ? {x: input.x} : {y: input.y};
}

export function assigned(o, flag, input) {
  try { o.target.value = flag ? {x: input.x} : {y: input.y}; return "assigned"; }
  catch (e) { return input.caught(e); }
}

export async function assignedAsync(o, flag, input) {
  o.target.value = flag ? {x: input.x} : {y: input.y}; return "assigned";
}

export function shared(o, flag, input) {
  try { const value = flag ? {x: input.x} : {y: input.y}; o.mark(value); return o.m(value); }
  catch (e) { return input.caught(e); }
}

export async function sharedAsync(o, flag, input) {
  const value = flag ? {x: input.x} : {y: input.y}; o.mark(value); return o.m(value);
}
