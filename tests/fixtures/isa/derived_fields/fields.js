export class B { constructor(...a) { this.args = a; } b = 1; }
export class Args extends B { w = this.b + 1; constructor(x, y) { super(x, y + 1); this.after = this.w; } }
export class Spread extends B { n = this.args.length; constructor(...xs) { super(...xs); } }
export class Implicit extends B { w = 2; }
export class Branches extends B { first = this.args[0]; constructor(c) { if (c) super(1); else super(2); } }
