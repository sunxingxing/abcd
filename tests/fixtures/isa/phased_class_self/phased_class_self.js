// A module with a user try is read through the phased route; the static
// initializer reads the class through its own inner binding.
export const log = [];
let flag;
try { flag = log.push('try'); } catch (e) { flag = -1; }
export class Counter {
  static start = 2;
  static next = Counter.start + 1;
  static label = Counter.name;
  static self = Counter;
  static same = Counter.self === Counter;
  static bump() { return ++Counter.next; }
  static seen = Counter.bump();
  value() { return Counter.next + flag; }
}
export function make() { return new Counter().value(); }
