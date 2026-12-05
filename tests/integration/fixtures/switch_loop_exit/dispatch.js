export function throwDefault(input, hooks) {
  const out = [];
  for (let i = 0; i < input.length; ++i) {
    let value = input[i];
    switch (typeof value) {
      case 'string': value = hooks.convert(value);
      case 'object': value = hooks.normalize(value); break;
      case 'function': break;
      default: throw hooks.error(value);
    }
    out.push(value);
  }
  return hooks.finish(out);
}

export function returnDefault(input, hooks) {
  const out = [];
  for (let i = 0; i < input.length; ++i) {
    let value = input[i];
    switch (typeof value) {
      case 'string': value = hooks.convert(value);
      case 'object': value = hooks.normalize(value); break;
      case 'function': break;
      default: return hooks.error(value);
    }
    out.push(value);
  }
  return hooks.finish(out);
}

export function breakOuter(input, hooks) {
  const out = [];
  outer: for (let i = 0; i < input.length; ++i) {
    let value = input[i];
    switch (typeof value) {
      case 'string': value = hooks.convert(value);
      case 'object': value = hooks.normalize(value); break;
      case 'function': break;
      default: break outer;
    }
    out.push(value);
  }
  return hooks.finish(out);
}
