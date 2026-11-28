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

export class RangeReceiver extends Base {
  constructor(hook, value) {
    const early = hook(arguments);
    if (early !== undefined) return early;
    super(value);
    this.read = () => this;
  }
}

export class SpreadReceiver extends Base {
  constructor(hook, values) {
    const early = hook(arguments);
    if (early !== undefined) return early;
    super(...values);
    this.read = () => this;
  }
}

export class CheckedReceiver extends Base {
  constructor(skip, value) {
    if (skip) return;
    super(value);
    this.read = () => this;
  }
}

export class RangeArgument extends Base {
  constructor(sink, early) {
    if (early) return {};
    super();
    this.read = () => this;
    sink.use('token', this.value);
  }
}

export class SpreadArgument extends Base {
  constructor(sink, early, values) {
    if (early) return {};
    super(...values);
    this.read = () => this;
    sink.use('token', this.value);
  }
}
