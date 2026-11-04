export class Base {
  constructor(...xs) { this.xs = xs; }
}
export class Lazy {
  constructor(make) { this.make = make; }
  get() { return this.make(); }
}
export class Holder extends Base {
  constructor(...args) {
    super(...args);
    this.lazy = new Lazy(() => [this.xs.length, new.target === Holder]);
  }
}
export let loaded = 'no';
try {
  loaded = globalThis.__restLoad();
} catch (e) {
  loaded = 'failed';
}
