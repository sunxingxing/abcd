export function run(receiver, input, index) {
  receiver.applyLabel(input.enabled
    ? (input.ready(index) ? input.first : ""
        + (typeof input.fallback[index]?.label === "number"
          ? input.fallback[index]?.label : input.fallback[index]?.label)
        + "~" + (new Formatter("format:" + input.fallback[index]?.time).start() + receiver)
        + " " + new Formatter("format:" + input.fallback[index]?.end).stop() + ";")
    : "");
}

export function make(receiver, input, index) {
  return () => {
    const start = input.seed();
    receiver.applyLabel(input.enabled
      ? (input.ready(index) ? ""
          + (typeof input.items[index]?.label === "number"
            ? input.items[index]?.label : input.items[index]?.label)
          + "~" + (new Formatter("format:" + input.items[index]?.time).start() + (input.flag ? start : " "))
          + " " + new Formatter("format:" + input.items[index]?.end).stop() + ";" : ""
          + (typeof input.fallback[index]?.label === "number"
            ? input.fallback[index]?.label : input.fallback[index]?.label)
          + "~" + (new Formatter("format:" + input.fallback[index]?.time).start() + (input.flag ? start : " "))
          + " " + new Formatter("format:" + input.fallback[index]?.end).stop() + ";")
      : "");
  };
}
