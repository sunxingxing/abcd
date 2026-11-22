export function make(read) {
  class Counter {
    get level() {
      return [Counter, Counter.base, this.value];
    }
    set level(value) {
      this.value = value;
    }
    show() {
      return this.level;
    }

    static base = read(Counter.name);
    static observed = new Counter().show();
  }
  return Counter;
}
