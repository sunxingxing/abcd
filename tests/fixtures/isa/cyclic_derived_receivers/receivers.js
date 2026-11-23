export const events = [];

export class Base {
  constructor(count) {
    events.push(count);
    if (count < 0) throw new RangeError("negative");
    this.values = [];
  }
}

export class NestedLoops extends Base {
  constructor(count) {
    super(count);
    for (let i = 0; i < count; ++i) {
      for (let j = 0; j < 2; ++j) this.values.push(i + j);
    }
    this.read = () => this.values.join(",");
  }
}

export class LoopBeforeSuper extends Base {
  constructor(count) {
    let index = 0;
    while (index < count) ++index;
    super(count);
    this.values.push(index);
    this.read = () => this.values.join(",");
  }
}

export class Branches extends Base {
  constructor(count) {
    if (count === 0) super(count);
    else super(count);
    while (count > 0) this.values.push(--count);
    this.read = () => this.values.join(",");
  }
}
