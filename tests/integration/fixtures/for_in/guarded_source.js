const renderers = {};
export function add(name, renderer) {
  renderers[name] = renderer;
}
export function pick() {
  if (renderers.svg) return 'svg';
  for (const name in renderers) {
    if (renderers[name]) return name;
  }
  return '';
}
