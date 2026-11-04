export function second(a, x = undefined) { return a; }
export function only(x = undefined) { return 1; }
export class Builder {
  constructor() { this.n = 1; }
  build(param = undefined) {
    const f = () => this.n;
    return f();
  }
}
