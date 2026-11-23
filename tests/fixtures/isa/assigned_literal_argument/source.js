export function plain(o, storage, read, later) {
  return o.send(1, storage.payload = { value: read() }, later());
}

export function captured(Client, storage, read, later) {
  function run(flag) {
    try {
      return new Client(flag).send(flag, destination.payload = {
        value: read(),
        method() { return this.value + flag; },
        arrow: () => flag
      }, later());
    } catch (error) {
      return error;
    }
  }
  const destination = storage;
  return run;
}

export function computed(o, storage, key, read, later) {
  return o.send(1, storage[key()] = { value: read() }, later());
}

export function array(o, storage, read, items, later) {
  return o.send(1, storage.payload = [read(), ...items], later());
}
