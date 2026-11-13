export class Example {
  get state() { return 1; }
  run(value: string): unknown[];
  run(value: number): unknown[];
  run(value: unknown) { return [this, value]; }
  other() { return 2; }
}
export let Wrapped;
try {
  Wrapped = class {
    get state() { return 1; }
    run(value: string): unknown[];
    run(value: number): unknown[];
    run(value: unknown) { return [this, value]; }
    other() { return 2; }
  };
} catch (error) { throw error; }
