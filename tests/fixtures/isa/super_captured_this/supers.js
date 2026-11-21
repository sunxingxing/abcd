export class Base {
  constructor() { this.log = []; this.children = [1, 2]; }
  make(ctx) { this.log.push('base-make ' + ctx); return 'node:' + ctx; }
  get label() { this.log.push('base-label'); return 'L'; }
  add(c, ctx) { this.log.push('add ' + c + ' ' + ctx); }
}
export class View extends Base {
  make(ctx) {
    this.node = super.make(ctx);
    if (this.children.length > 0) this.children.forEach(c => this.add(c, ctx));
    return this.node;
  }
  get label() {
    const self = () => this;
    return super.label + ':' + (self() === this);
  }
  keyed() {
    const f = () => this.log.length;
    return [super['label'], f()];
  }
  caught(cb) {
    const prior = super.make('phase');
    let result;
    try {
      result = cb(this, prior);
    } catch (e) {
      result = e.message;
    }
    const show = () => this.add(prior, result);
    show();
    return result;
  }
}
