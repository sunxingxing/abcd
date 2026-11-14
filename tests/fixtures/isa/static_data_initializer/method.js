export class Held {
  static values = {read() { return 1; }};
  static read() { return Held.values; }
}
