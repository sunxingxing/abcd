export function* run(flag, values) {
  if (flag) throw new TypeError('invalid mode');
  for (let i = 0; i < values.length; ++i) yield values[i];
}
