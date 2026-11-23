class Base {}

export class Child extends Base {
  constructor(items, sink) {
    super();
    this.items = items;
    this.deleted = [];
    this.update = (item) => {
      if (!this.deleted.some(other => other.q === item.q)) this.deleted.push(item);
      try {
        const remaining = [];
        for (const row of this.items) {
          if (!this.deleted.some(other => other.q === row.q)) remaining.push(row);
        }
        return sink.done(remaining);
      } catch (error) {
        return sink.fail(error);
      }
    };
  }
}
