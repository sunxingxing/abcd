export function* run(input, report) {
  try {
    for (let i = 0; i < input.length; ++i) yield input[i + 1];
  } catch (error) {
    report(error);
  }
}
