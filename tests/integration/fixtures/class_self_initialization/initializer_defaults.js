export class C {
  static wait = 12;
  static withBody = (fn, wait = C.wait) => {
    const callback = () => fn();
    return [callback, wait, C.wait];
  };
}

export class D {
  static wait = 24;
  static signatureOnly = (fn, wait = D.wait) => {
    const callback = () => fn();
    return [callback, wait];
  };
}
