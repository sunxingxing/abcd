export function flat(first, second, observe) {
  let shared;
  try {
    return observe({left: (shared = first.width), top: shared});
  } catch (error) {
    return observe(error);
  }
}
