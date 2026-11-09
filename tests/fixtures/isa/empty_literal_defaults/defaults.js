export function collect(item, into = [], seen = {}) {
  if (seen[item]) return into;
  seen[item] = true;
  into.push(item);
  return into;
}
export function options(name, opts = {}, tags = [], level = opts.level) {
  return [name, Array.isArray(opts), Array.isArray(tags), opts.flag === undefined ? 'none' : opts.flag, tags.length, level];
}
export class Store {
  constructor(id, meta = {}) { this.id = id; this.meta = meta; }
  put(key, value, extra = {}) { extra.key = key; this.meta[key] = value; return extra; }
}
export const fresh = (o = {}) => o;
