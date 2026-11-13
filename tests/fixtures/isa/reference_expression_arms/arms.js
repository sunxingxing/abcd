export function invoke(o, a) {
  return o.m(a.f() ? (a.data.name || 'prefix' + a.data.id + '') : a.data.id);
}
export function factory(o, a) {
  return function() {
    return o.m(a.f() ? (a.data.name || 'prefix' + a.data.id + '') : a.data.id);
  };
}
export function callFallback(o, a) {
  return o.m(a.f() ? (a.data.name || a.g(a.data.id)) : a.data.id);
}
export function update(o) {
  o.scripts = [{script: o.webview?.getScript() || '', rules: ['*']}];
}
export function value(o) {
  return [{script: o?.getScript() || '', rules: ['*']}];
}
