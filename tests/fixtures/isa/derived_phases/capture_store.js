export function lateStore(Base, visit) {
  return class extends Base {
    constructor(value) {
      super(value);
      const receiver = () => this;
      let other = 0;
      const read = () => other;
      try {
        other = value;
        visit(receiver);
        visit(read);
      } catch (error) {
        visit(error);
        throw error;
      }
      throw value;
    }
  };
}
