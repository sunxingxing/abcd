export async function invoke(target, input, observe) {
  return await target.run(input, {
    get value() { return observe(input); },
    type: -input,
    args: [input],
  });
}

export async function returnCall(target, input, observe) {
  return target.run(input, {
    get value() { return observe(input); },
    type: -input,
  });
}
