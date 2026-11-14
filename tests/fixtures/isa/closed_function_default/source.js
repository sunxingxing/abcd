export function bind(a, b, c, predicate = () => false) {
  return (mode, replacement) => {
    if (mode === 'read') return predicate;
    if (mode === 'write') { predicate = replacement; return predicate; }
    return predicate(a, b, c);
  };
}
export function captureFactory(value) {
  return function(callback = () => value) {
    return (mode, replacement) => {
      if (mode === 'write') { value = replacement; return callback(); }
      return mode ? callback() : callback;
    };
  };
}
