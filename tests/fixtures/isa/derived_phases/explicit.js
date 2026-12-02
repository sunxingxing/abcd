export class Base {
  constructor(log) {
    log.base();
  }
}

export class Derived extends Base {
  constructor(log, candidate) {
    super(log);
    try {
      log.use(candidate);
    } catch (error) {
      log.report(error);
    }
    return candidate;
  }
}
