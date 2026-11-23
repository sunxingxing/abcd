class Base {}

export class Child extends Base {
  constructor(sink, model) {
    super();
    this.data = model;
    this.head = model;
    this.trigger = () => {
      try {
        return sink.send(this.head, this.data?.tag || "", {
          requestType: this.data?.requestType ?? "",
        });
      } catch (error) {
        return error.message;
      }
    };
  }
}
