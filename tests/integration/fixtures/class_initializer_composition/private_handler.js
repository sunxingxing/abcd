export function create() {
  class Counter {
    #count = 17;
    read() { return this.#count; }
  }
  try {
    globalThis.event(new Counter().read());
  } catch (error) {
    globalThis.peek(() => error.name);
    throw error;
  }
  return Counter;
}
