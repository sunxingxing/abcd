export function withSelection(receiver, prompt, input) {
  try {
    return receiver.observe(
      "tag",
      prompt?.value ?? "",
      new Map([["flag", input?.open ? "1" : "0"]]),
    );
  } catch (error) {
    return error;
  }
}

export function withCount(receiver, prompt, input) {
  try {
    return receiver.observe(
      "tag",
      prompt?.value ?? "",
      new Map([["listCount", input.counter.value]]),
    );
  } catch (error) {
    return error;
  }
}
