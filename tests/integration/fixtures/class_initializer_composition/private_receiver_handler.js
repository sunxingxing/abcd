export function create() {
  class Vault {
    #code = 4;
    read() { return this.#code; }
  }
  try {
    Vault.prototype.read.call({});
  } catch (error) {
    globalThis.event(error.name);
  }
  return Vault;
}
