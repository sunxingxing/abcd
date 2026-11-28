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

export function makeSingleton(Parent) {
  let instance;
  return class extends Parent {
    constructor(...values) {
      if (instance === undefined) instance = super(...values);
      return instance;
    }
  };
}

export class ReturnOrSpread extends Base {
  constructor(override, values) {
    if (override !== undefined) return override;
    super(...values);
  }
}

export class CheckedReturn extends Base {
  constructor(skip, values) {
    if (skip) return;
    super(...values);
  }
}
