export function create(read, write) {
  return {
    head: 1,
    get value() { return read.call(this); },
    set value(next) { write.call(this, next); },
    get readonly() { return read.call(this); },
    tail: 2
  };
}

export function replace(read, write) {
  return {
    head: 1,
    get value() { throw new Error('replaced getter'); },
    tail: 2,
    set value(next) { write.call(this, next); },
    get readonly() { return read.call(this); },
    get value() { return read.call(this); }
  };
}
