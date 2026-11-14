try { Math.abs(-1); } catch (error) {}
export class Flags {
  static read() { return Flags.values; }
  static empty;
  static values = {enabled: true, disabled: false, count: 17, label: "flags", absent: null};
}
export function make() {
  return class Fresh {
    static read() { return Fresh.values; }
    static values = {enabled: true, disabled: false};
  };
}
