export function second(a, x = undefined) { return a; }
export function only(x = undefined) { return 1; }
export class Builder {
  constructor() { this.n = 1; }
  build(param = undefined) {
    const f = () => this.n;
    return f();
  }
}

export function captureTail(first, ignored = undefined, last) {
  return () => [first, last];
}

export function captureBoth(ignored = undefined, first, last) {
  return () => [last, first];
}

export class Captured {
  constructor(label) { this.label = label; }
  method(first, ignored = undefined, last) {
    return () => [this.label, first, last];
  }
  argumentMethod(first, ignored = undefined, last) {
    return () => [this.label, first, last, arguments[1]];
  }
}

export function comparison(first, ordinary, last) {
  ordinary === undefined;
  return () => [first, last];
}

export function effectful(call, value = call(), last) {
  return () => [value, last];
}

export function capturedRest(first, ignored = undefined, ...rest) {
  return () => [first, rest];
}

export function directArguments(ignored = undefined) {
  return arguments;
}

export function capturedArguments(ignored = undefined) {
  return () => arguments;
}
