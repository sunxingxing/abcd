export function entry(o) {
  return ['id', o.id ?? ''];
}
export function entries(o) {
  return [['id', o.id ?? ''], ['token', o.token || 'none']];
}
export function headers(o) {
  return new Map([['liveId', o.liveId ?? ''], ['cmd', o.cmd ?? '']]);
}
export function tail(o) {
  return [1, 2, o.a ? o.b : o.c];
}
