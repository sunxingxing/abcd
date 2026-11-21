export function flat(first, second, observe) {
  try {
    return observe({
      left: (first.width - second.width) / 2,
      top: (first.height - second.height) / 2,
    });
  } catch (error) {
    return observe(error);
  }
}

export function nested(first, second, observe) {
  try {
    return observe({
      left: (first.width - second.width) / 2,
      inset: {top: (first.height - second.height) / 2},
      depth: (first.depth - second.depth) / 2,
    });
  } catch (error) {
    return observe(error);
  }
}

export function array(first, second, observe) {
  try {
    return observe([(first.width - second.width) / 2, (first.height - second.height) / 2]);
  } catch (error) {
    return observe(error);
  }
}

export function across(first, second, observe) {
  let scale;
  try {
    const box = {left: (first.width - second.width) / (scale = 2)};
    return observe(box, scale);
  } catch (error) {
    return observe(error);
  }
}
