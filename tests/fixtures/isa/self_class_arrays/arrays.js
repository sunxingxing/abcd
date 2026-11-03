// Self-referencing classes whose static fields build array literals, possibly
// running user code (generated lookup tables).
export class Table {
  static MASK = 0x5412;
  static ROWS = [Int32Array.from([21522, 0]), Int32Array.from([20773, 1])];
  static FLAT = [1, 2, 3];
  static lookup(i) { return Table.ROWS[i][0] ^ Table.MASK; }
  sum() { return Table.FLAT.reduce((a, b) => a + b, 0); }
}
