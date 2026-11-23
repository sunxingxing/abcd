export function run(input, log, expose) {
  let cleanups = 0;
  expose(() => cleanups);
  for (let i = 0; i < input.length; ++i) {
    try {
      const row = input[i];
      if (!row) continue;
      const list = [];
      row.forEach(value => list.push(value));
      log.push(() => list);
    } finally {
      ++cleanups;
    }
  }
  return cleanups;
}
