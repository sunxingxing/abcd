export function direct(target, input, format) {
  return target.present(input.enabled
    ? "" + format(input.date, {kind: 1, data: []}) + ":"
      + ((input.mode === 1 || input.mode === 2) && input.now === input.info?.date?.code
        ? format(input.date, {kind: 2, data: []})
        : format(input.date, {kind: 3, data: []}))
      + input.suffix
    : "");
}

export function captured(target, input, format) {
  return () => target.present(input.enabled
    ? "" + format(input.date, 1) + ":"
      + ((input.mode === 1 || input.mode === 2) && input.now === input.info?.date?.code
        ? format(input.date, 2) : format(input.date, 3))
      + "."
    : "");
}
