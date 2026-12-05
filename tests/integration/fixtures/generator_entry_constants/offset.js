export function* run(input) {
  for (let i = 0; i < input.length; ++i) yield input[i + 1];
}
