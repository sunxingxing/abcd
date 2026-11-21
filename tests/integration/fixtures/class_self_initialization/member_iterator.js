export class Tracker {
  static code = 7;
  static tracked = [Tracker.code, 9];

  static visit(consume) {
    for (const item of Tracker.tracked) consume(item);
  }

  static beforeLoop(consume) {
    let items;
    try {
      const snapshot = Tracker;
      consume("before");
      items = snapshot.tracked;
    } catch (error) {
      throw error;
    }
    for (const item of items) consume(item);
  }

  static inLoop(consume) {
    for (const item of Tracker.tracked) {
      try {
        const snapshot = Tracker;
        consume("inside");
        consume(snapshot.code + item);
      } catch (error) {
        throw error;
      }
    }
  }
}
