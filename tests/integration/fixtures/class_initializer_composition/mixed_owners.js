export class Early {
  get owner() { return Early; }
}

export class C {
  static x = event('initialize');
}

export class Access {
  get owner() { return Access; }
  get initialized() { return C.x; }
}
