export function arrayArgument(receiver, input, flag) {
  try {
    return receiver.observe(flag ? [...input] : []);
  } catch (error) {
    return error;
  }
}

export function projectedArgument(receiver, input, flag) {
  try {
    return receiver.observe(flag ? [...input].tag : []);
  } catch (error) {
    return error;
  }
}

export function guardedArgument(receiver, input) {
  try {
    return receiver.observe(input && input.tag > 0 ? [...input].tag : []);
  } catch (error) {
    return error;
  }
}

export function plainProjection(receiver, input) {
  return receiver.observe(input && input.tag > 0 ? [...input].tag : []);
}

export function plainElement(receiver, input) {
  return receiver.observe(input && input.tag > 0 ? [...input][0] : []);
}
