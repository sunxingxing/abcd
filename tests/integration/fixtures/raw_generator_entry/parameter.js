export class Sample {
  *iterate({read = this.fallback} = {}) { yield read; }
  another(value) { return value + 1; }
}
