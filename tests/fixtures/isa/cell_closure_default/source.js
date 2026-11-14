export function bind(a, b, c, predicate = () => false) {
  return (mode, replacement) => {
    if (mode === 'read') return predicate;
    if (mode === 'write') { predicate = replacement; return predicate; }
    return predicate(a, b, c);
  };
}
export function captured(value, callback = () => value) {
  return mode => mode ? callback() : callback;
}
