import { conf } from './conf.js';
export class Widget {
  static base = 10;
  constructor(tag) { this.tag = tag; }
  size(n = conf.size) {
    const scale = () => this.tag.length;
    return n * scale();
  }
  offset(n = Widget.base, m = n + conf.step) {
    const label = () => this.tag + ':';
    return [label() + n, m];
  }
  literal(n = 3) {
    const f = () => this.tag;
    return f() + n;
  }
}
