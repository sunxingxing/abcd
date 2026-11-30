class Owner {
  #value = 1;
  read() { return this.#value; }
  write(value) { this.#value = value; }
  has(value) { return #value in value; }
}

const instance = new Owner();
const child = Object.create(instance);
const wrapper = new Proxy(instance, {});
const keys = Reflect.ownKeys(instance);
const symbols = Object.getOwnPropertySymbols(instance);
const symbol = symbols[0];
const description = symbol?.description ?? null;
const reflected = symbol ? instance[symbol] : null;
const errors = [];
for (const receiver of [child, wrapper, {}]) {
  try {
    Owner.prototype.read.call(receiver);
    errors.push(null);
  } catch (error) {
    errors.push(error.name);
  }
}
const presence = [instance.has(instance), instance.has(child), instance.has(wrapper)];
Object.freeze(instance);
let frozenWrite = null;
try { instance.write(9); }
catch (error) { frozenWrite = error.name; }
globalThis.abcdOracleTrace = JSON.stringify({
  keyCount: keys.length, symbolCount: symbols.length, description, reflected,
  errors, presence, frozenWrite, after: instance.read(),
});
