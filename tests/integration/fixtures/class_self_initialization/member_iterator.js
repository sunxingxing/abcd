export class Tracker {
  static code = 7;
  static tracked = [Tracker.code, 9];

  static visit(consume) {
    for (const item of Tracker.tracked) consume(item);
  }
}
