export function branch(o) {
  if (o.flag) {
    function read() { return value; }
    o.before(read);
    let value = o.start();
    o.after(read);
    return read;
  }
  return null;
}
export function arrow(o) {
  if (o.flag) {
    const read = () => value;
    o.before(read);
    let value = o.start();
    o.after(read);
    return read;
  }
  return null;
}
export function nested(o) {
  if (o.flag) {
    if (o.inner) {
      const read = () => value;
      o.before(read);
      let value = o.start();
      o.after(read);
      return read;
    }
  }
  return null;
}
