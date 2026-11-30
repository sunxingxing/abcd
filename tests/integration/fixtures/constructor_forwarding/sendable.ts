class Progress {
  value: number;
  constructor() {
    "use sendable";
    this.value = 1;
  }
}
export class Base {
  constructor(...values: number[]) { this.values = values; }
  values: number[];
}
export class Derived extends Base {
  progress = new Progress();
  names: string[] = [];
}
