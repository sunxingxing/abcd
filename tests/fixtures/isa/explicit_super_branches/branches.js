class Base {
  constructor(...values) {
    this.values = values;
  }
}

export class Mixed extends Base {
  constructor(value) {
    if (value instanceof Array) super(...value);
    else super();
  }
}

export class Reverse extends Base {
  constructor(value) {
    if (value instanceof Array) super();
    else super(...value);
  }
}

export class Both extends Base {
  constructor(value) {
    if (value instanceof Array) super(...value);
    else super(...[]);
  }
}
