export function array(o, flag, x, wrap, later) {
  return o.m(flag ? wrap([x]) : x, later(x));
}
export function nested(o, flag, x, wrap, later) {
  return o.m(flag === true ? wrap([x]) : flag === null ? x : x + '!', later(x));
}
export function object(o, flag, x, wrap, later) {
  return o.m(flag ? wrap({x, inner: [x]}) : wrap([x, {x}]), later(x));
}
export function effects(o, flag, x, wrap, later) {
  return o.m(flag ? wrap([later(x)]) : wrap({x: later(x)}), later(x));
}
