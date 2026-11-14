export class Base {
  value(x) { this.log.push(['base', this.id, x]); return this.id + x; }
  get label() { this.log.push(['get', this.id]); return this.id; }
  set label(x) { this.log.push(['set', this.id, x]); this.id = x; }
}
export class View extends Base {
  constructor(id) { super(); this.id = id; this.log = []; }
  callback() { return x => super.value(x); }
  nested() { return () => x => super.value(x) + super.label; }
  setter() { return x => super.label = x; }
  guarded() { return x => { try { return super.value(x); } catch (e) { return e.message; } }; }
  asynchronous() { return async x => { await x; return super.value(x); }; }
}
