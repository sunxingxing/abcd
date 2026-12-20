export function create() {
  class Token {
    #secret = 3;
    read() { return [#secret in this, #secret in {}]; }
  }
  try {
    globalThis.event(new Token().read());
  } catch (error) {
    throw error;
  }
  return Token;
}
