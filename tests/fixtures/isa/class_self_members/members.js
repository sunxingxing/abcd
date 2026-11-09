export class Combined {
  value = 1;
  count = 0;
  static base = 7;
  static copy = Combined.base;
  static list = [Combined.base, 2];
  static instance = new Combined();
  bump() {
    this.count = this.count + 1;
    return this.count;
  }
  methods(value) {
    return {
      get() {
        return value;
      },
      owner() {
        return Combined.instance;
      },
      plain: 3,
    };
  }
}
