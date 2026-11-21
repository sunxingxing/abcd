export function ordinaryCatch(Base, visit) {
  return class extends Base {
    constructor(value) {
      super(value);
      try { visit(this); } catch (error) { visit(error); }
    }
  };
}

export function zeroArgCatch(Base, visit) {
  return class extends Base {
    constructor() {
      super();
      try { visit(this); } catch (error) { visit(error); }
    }
  };
}

export function protectedRethrow(Base, visit) {
  return class extends Base {
    constructor(value) {
      try {
        super(value);
      } catch (error) {
        visit(error);
        throw error;
      }
      visit(this);
    }
  };
}

export function protectedRetry(Base, visit) {
  return class extends Base {
    constructor(value, fallback) {
      try { super(value); } catch (error) { super(fallback); }
      visit(this);
    }
  };
}

export function threeInitializers(Base, visit) {
  return class extends Base {
    constructor(mode, value) {
      if (mode === 0) {
        super(value);
      } else if (mode === 1) {
        super(1);
      } else {
        super(2);
      }
      try { visit(this); } catch (error) { visit(error); }
    }
  };
}

export function memberOrder(Base, visit) {
  return class extends Base {
    constructor(value, object, argument) {
      super(value);
      try { object.run(argument()); } catch (error) { visit(error); }
    }
  };
}

export function checkedReceiverArguments(Base, visit) {
  return class extends Base {
    constructor(value, object, argument) {
      super(value);
      try {
        object.run(this.arg, argument(), this.tail);
      } catch (error) {
        visit(error);
      }
    }
  };
}

export function capturedReceiver(Base, visit) {
  return class extends Base {
    constructor(value, receiver, extra) {
      super(value);
      const remember = () => this;
      try {
        receiver.run(this.arg, extra(), this.tail);
      } catch (error) {
        visit(error);
      }
      visit(remember);
    }
  };
}

export function capturedJoinedReceiver(Base, visit) {
  return class extends Base {
    constructor(value) {
      if (value === 0) {
        super(1);
      } else if (value === 2) {
        super(2);
      } else {
        super(value);
      }
      const later = () => this;
      try { visit(later); } catch (error) { visit(error); }
    }
  };
}

export function capturedNestedReceiver(Base, visit) {
  return class extends Base {
    constructor(value) {
      super(value);
      const later = () => () => this;
      try { visit(later); } catch (error) { visit(error); }
    }
  };
}
