export function select(target, source, enabled = false) {
  const output = [];
  for (const key in source) {
    if (enabled && typeof target[key] === 'object' && typeof source[key] === 'object') {
      output.push(key);
    } else {
      target[key] = source[key];
    }
  }
  return output;
}
