export class Example {
  get state() { return 1; }
  run(value: string): unknown[];
  run(value: number): unknown[];
  run(value: unknown) { return [this, value]; }
  other() { return 2; }
  static get state() { return 3; }
  static run(value: string): unknown[];
  static run(value: number): unknown[];
  static run(value: unknown) { return [this, value]; }
  static other() { return 4; }
}
export let Wrapped;
try {
  Wrapped = class {
    get state() { return 1; }
    run(value: string): unknown[];
    run(value: number): unknown[];
    run(value: unknown) { return [this, value]; }
    other() { return 2; }
    static get state() { return 3; }
    static run(value: string): unknown[];
    static run(value: number): unknown[];
    static run(value: unknown) { return [this, value]; }
    static other() { return 4; }
  };
} catch (error) { throw error; }
