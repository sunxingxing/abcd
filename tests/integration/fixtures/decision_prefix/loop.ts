export function run(skip, value, sink) {
  try {
    if (!skip) {
      while (sink.next()) {
        if (sink.skip(value)) break;
        sink.visit(value);
      }
      if (!sink.test()) return 0;
    }
    return sink.shared();
  } catch (error) {
    return sink.caught(error);
  }
}
