export function create() {
  class Cache {
    static #data = 12;
    read() { return Cache.#data; }
  }
  try {
    return new Cache().read();
  } catch (error) {
    return error.name;
  }
}
