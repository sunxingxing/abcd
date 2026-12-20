class Tracker {
  #amount = 9;
  static contains(item) { return #amount in item; }
  static inspect(item) { return item.#amount; }
  get amount() { return this.#amount; }
}
export function create() { return Tracker; }
