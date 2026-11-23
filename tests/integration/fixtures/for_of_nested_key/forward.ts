export function run(values, sink) {
  for (const key of values) {
    try {
      for (const item of key.items) {
        if (item.stop) break;
        sink.hit(item.value);
      }
    } catch (error) {
      sink.handle(key, error);
    }
    sink.use(key);
  }
}
