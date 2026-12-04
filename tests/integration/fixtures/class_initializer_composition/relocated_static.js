export class Before {
  static x = event('before');
}

const [first, second] = globalThis.values;
export const previous = [first, second];

export class C {
  static x = event('after');
}
