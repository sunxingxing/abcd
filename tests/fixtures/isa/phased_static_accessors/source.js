try { Math.abs(-1); } catch (error) {}
export class Flags {
  static get state() { return Flags.values; }
  static set state(value) { Flags.values = value; }
  static values = {enabled: true, disabled: false};
}
export function make() {
  try { Math.abs(-1); } catch (error) {}
  return class Fresh {
    static get state() { return Fresh.values; }
    static set state(value) { Fresh.values = value; }
    static values = {enabled: true, disabled: false};
  };
}
