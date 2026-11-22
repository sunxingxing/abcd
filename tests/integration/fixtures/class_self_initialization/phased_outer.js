export const events = [];
let source = {id: 7};
try {
  events.push('before');
} catch (error) {
  events.push(error.name);
}

export class C {
  static self = C;
  static captured = C.read(source);
  static read(value) {
    events.push('read');
    return value;
  }
  static later() { return source; }
}

export function replace(value) { source = value; }

export function factory(initial, before) {
  let source = initial;
  try {
    before();
  } catch (error) {
    before(error);
  }
  class C {
    static self = C;
    static captured = C.read(source);
    static read(value) { return value; }
    static later() { return source; }
    static replace(value) { source = value; }
  }
  return C;
}
