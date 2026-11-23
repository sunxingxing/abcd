export function run(o, convert, input, after) {
  try {
    return o.outer(convert.transform(input?.model?.id), input?.model?.label,
      undefined, input?.model?.info?.name, after.make());
  } catch (error) {
    return after.catch(error);
  }
}

export function chained(o, convert, input, after, done) {
  try {
    return o.outer(convert.transform(input?.model?.id), input?.model?.label,
      undefined, input?.model?.info?.name, after.make()).then(done);
  } catch (error) {
    return after.catch(error);
  }
}

export class Captured {
  constructor(o, convert, input, after) {
    this.input = input;
    this.after = after;
    this.o = o;
    this.run = () => {
      try {
        return this.o.outer(convert.transform(this.input?.model?.info?.id),
          this.input?.model?.label, undefined, this.input?.model?.info?.name,
          this.after.make());
      } catch (error) {
        return this.after.catch(error);
      }
    };
  }
}
