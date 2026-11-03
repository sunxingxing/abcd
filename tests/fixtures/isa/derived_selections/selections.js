export class Base {
  constructor(seed) { this.seed = seed; }
}
export class Optional extends Base {
  constructor(log, seed) {
    super(seed);
    log.info("id:" + this.r?.id() + " falcon:" + this.s?.f());
  }
}
export class Choice extends Base {
  constructor(log, seed) {
    super(seed);
    log.info(this.a ? "x" : "y", this.b);
  }
}
export class Nullish extends Base {
  constructor(log, seed) {
    super(seed);
    log.set(this.v ?? seed, this.a && this.b);
  }
}
