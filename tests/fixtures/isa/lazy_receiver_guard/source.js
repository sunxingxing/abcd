export class Base {
  constructor(config) { this.config = config; }
}

export class Derived extends Base {
  constructor(config) {
    super(config);
    this.run = input => {
      let mode = input.mode;
      try { if (input.turn) mode = input.next; } catch (e) { }
      if (mode === 'a' && this.config?.model.hasData) return this.config.yes;
      if (mode !== 'b' || this.config?.hide) return this.config?.no;
      return mode;
    };
  }
}
