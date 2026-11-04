export class Config {
  static get normal() { return 'normal'; }
  static get elder() { return Config.base + 1; }
  static set level(v) { Config.base = v * 2; }
}
Config.base = 10;
export class Mixed {
  static get count() { return Mixed.items.length; }
  static add(x) { Mixed.items.push(x); return Mixed.count; }
  get self() { return this.tag; }
  set self(v) { this.tag = v; }
}
Mixed.items = [];
export class OnlySetter {
  static set value(v) { OnlySetter.seen = v; }
}
