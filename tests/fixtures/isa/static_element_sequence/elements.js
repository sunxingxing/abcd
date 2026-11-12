export let base;
export let observe;
export function install(b, o) { base=b; observe=o; }
export function make() {
  return class Mixed extends base {
    static first = observe('first', Mixed);
    static { observe('block-a', this); this.first = observe('write', this); }
    static second = observe('second', this);
    static { observe('block-b', this); }
  };
}
