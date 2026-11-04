export function positive(api, p) {
  api.f((p?.length ?? 0) > 0);
}
export function scaled(api, p) {
  return api.g((p?.n ?? 5) * 5, p);
}
export function plain(api, p, q) {
  api.h(q, (p ?? 0) > 0);
}
export function stored(o, p) {
  o.v = (p?.size ?? 1) - 1;
  return o.v;
}
export function empty(api, p) {
  api.f((p?.length ?? 0) === 0);
}
export function same(api, p, q) {
  api.h(q, (p ?? 0) === 0);
}
