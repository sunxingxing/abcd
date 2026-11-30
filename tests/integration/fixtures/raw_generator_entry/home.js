class Base {
  read() { return 9; }
}
export class Sample extends Base {
  *iterate() { yield super.read(); }
  another(value) { return value + 1; }
}
