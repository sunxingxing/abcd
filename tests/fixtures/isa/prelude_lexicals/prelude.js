function wrap(bytes) { return {bytes, offset: 0, limit: bytes.length}; }
function atEnd(bb) { return bb.offset >= bb.limit; }
export function decode(binary) {
  return zdecode(wrap(binary));
}
export function encode(message) {
  const bb = take();
  zencode(message, bb);
  return bb.bytes.slice(0, bb.limit);
}
export function zdecode(bb) {
  const out = [];
  while (!atEnd(bb)) {
    const b = bb.bytes[bb.offset];
    bb.offset = bb.offset + 1;
    out.push(b * scale);
  }
  return out;
}
export function zencode(message, bb) {
  for (let i = 0; i < message.length; ++i) {
    bb.bytes[bb.limit] = message[i];
    bb.limit = bb.limit + 1;
  }
}
function take() {
  const bb = stack.pop();
  if (!bb) return {bytes: [], offset: 0, limit: 0};
  bb.offset = bb.limit = 0;
  return bb;
}
export function give(bb) { stack.push(bb); return stack.length; }
let stack = [];
let scale = 3;
