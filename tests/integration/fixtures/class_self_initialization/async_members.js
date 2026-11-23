export class AsyncEnv {
  static state = 2;
  static self = AsyncEnv;
  static echo(value) { return value; }
  static async run(value) {
    await AsyncEnv.echo(value);
    return AsyncEnv.state;
  }
  static nested(seed) {
    const offset = seed();
    return class Nested {
      read(useGlobal) { return useGlobal ? offset + globalThis.$value1 : AsyncEnv; }
    };
  }
}

export class HandledEnv {
  static self = HandledEnv;
  static echo(value) { return value; }
  static async run(value) {
    try {
      return await HandledEnv.echo(value);
    } catch (error) {
      return error;
    }
  }
}
