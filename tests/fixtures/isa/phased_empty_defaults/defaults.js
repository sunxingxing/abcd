export function record(map, key, out = {}, tags = []) {
  try {
    out.value = map[key];
    tags.push(key);
    return [out, tags];
  } catch (e) {
    return ['caught', e.message, out, tags];
  }
}
export async function gather(source, into = [], seen = {}, limit = 3) {
  for (const item of await source) {
    if (seen[item] || into.length >= limit) continue;
    seen[item] = true;
    into.push(item);
  }
  return [into, Array.isArray(seen)];
}
export class Loader {
  static async load(fetcher, options = {}) {
    try {
      const data = await fetcher(options);
      return [data, options];
    } catch (e) {
      options.error = e.message;
      return options;
    }
  }
  async later(cb, queue = []) {
    queue.push(1);
    await null;
    return cb(() => queue.length);
  }
}
