export class C {
  value = globalThis.event('initialization');

  constructor(label = globalThis.event('parameter')) {
    this.value = label;
  }
}
