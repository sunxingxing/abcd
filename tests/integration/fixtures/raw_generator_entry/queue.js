export class Queue {
  drain(read) {
    return (function* (read) {
      while (read.ready()) {
        yield read.take();
      }
    })(read);
  }
  *iterate(read) {
    while (read.ready()) {
      yield read.take();
    }
  }
}
