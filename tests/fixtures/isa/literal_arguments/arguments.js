export function place(api, dlg, d) {
  api.update({x: dlg.pos?.x || d, y: dlg.pos?.y || d});
}
export function fallback(api, p, d) {
  api.update({x: p?.x || d});
}
export function mixed(api, p, d) {
  return api.update(1, {x: 1, y: p?.y ?? d, z: (p ? p.z : d) || d}, d);
}
export function chosen(api, p, d) {
  api.update({x: (p ? p.x : d) || d});
}
