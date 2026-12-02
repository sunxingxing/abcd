export class C {
  value = globalThis.event('initialization');

  constructor(label = 'default', number = -1.25) {
    this.value = [this.value, label, number];
  }
}
