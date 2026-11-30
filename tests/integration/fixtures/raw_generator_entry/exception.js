export class Sample {
  *iterate() {
    try {
      yield this.read();
    } catch (error) {
      yield error;
    }
  }
  another(value) { return value + 1; }
}
