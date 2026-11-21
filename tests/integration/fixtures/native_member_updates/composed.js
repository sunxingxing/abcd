export function constructed(ctx, key, make, label) {
  return ctx.map.set(key, new make(label, ctx.index++));
}
export function called(ctx, key, make) {
  return ctx.map.set(key, make(ctx.index++));
}
export function combined(ctx, key) {
  return ctx.map.set(key, ctx.index++ + 1);
}
export function preceding(ctx, key, make, label) {
  return ctx.map.set(make(label), ctx.index++);
}
export function captured(make) {
  return function (ctx, key, label) {
    return ctx.map.set(key, new make(label, ctx.index++));
  };
}
export function multiple(ctx, key, make, label) {
  return ctx.map.set(make(ctx.index++), new make(label, ctx.index++));
}
