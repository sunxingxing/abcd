export function leaf(value) { return value; }
export function replace(next) { leaf = next; }
export function make() { return { read(value) { return leaf(value); } }; }
export function makeAsync() { return { async read(value) { return leaf(value); } }; }
