"use shared";
export class Chain {
  static head: Chain;
  tail: Chain;
  weight: number = 1;
  constructor() { "use sendable"; }
  link(next: Chain) { this.tail = next; return next; }
  static start() { Chain.head = new Chain(); return Chain.head; }
}
